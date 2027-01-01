/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/HashTable.h>
#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/QuickSort.h>
#include <AK/ScopeGuard.h>
#include <AK/StringBuilder.h>
#include <LibDatabase/Database.h>
#include <LibMain/Main.h>
#include <LibURL/Parser.h>
#include <LibWebView/Application.h>
#include <LibWebView/BookmarkStore.h>
#include <LibWebView/BrowserOwnedNavigation.h>
#include <LibWebView/BrowsingSession.h>
#include <LibWebView/CanonicalDocument.h>
#include <LibWebView/CanonicalNavigation.h>
#include <LibWebView/ContentBlocking.h>
#include <LibWebView/ContentBlockingLog.h>
#include <LibWebView/Customization/Manager.h>
#include <LibWebView/Customization/Runtime.h>
#include <LibWebView/DashboardStore.h>
#include <LibWebView/HibernationProcessHandle.h>
#include <LibWebView/ProcessManager.h>
#include <LibWebView/ProcessType.h>
#include <LibWebCommon/Loader/DynamicContentBlockingRules.h>
#include <LibWebView/Identity/Service.h>
#include <LibWebView/NavigationLoader.h>
#include <LibWebView/SessionStore.h>
#include <LibWebView/TabModel.h>
#include <LibWebView/TabModelSnapshot.h>
#include <LibWebView/WebContentClient.h>
#include <LibRequests/Request.h>
#include <LibRequests/RequestClient.h>
#include <UI/Qt/Application.h>
#include <UI/Qt/BrowserWindow.h>
#include <UI/Qt/BookmarkDialog.h>
#include <UI/Qt/ChromeStyle.h>
#include <UI/Qt/Menu.h>
#include <UI/Qt/StringUtils.h>
#include <UI/Qt/SystemAppearance.h>
#include <UI/Qt/TabStripView.h>
#include <UI/Qt/TabWindowDragRegistry.h>

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QCoreApplication>
#include <QDialog>
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QEventLoop>
#include <QImage>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMouseEvent>
#include <QMimeData>
#include <QPainter>
#include <QPointer>
#include <QScrollBar>
#include <QStatusBar>
#include <QTimer>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <functional>
#include <memory>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>

namespace Ladybird {

class TabStripViewTestAccess {
public:
    static Optional<String> issue(TabStripView& source, WebView::ModelItemId item)
    {
        if (!source.m_native_drag_ticket_callback)
            return {};
        return source.m_native_drag_ticket_callback(item);
    }

    static bool dispatch(TabStripView& target, QObject const* source, StringView nonce, QPoint global_position, Optional<WebView::ModelItemId> item)
    {
        QMimeData mime;
        auto bytes = nonce.bytes();
        mime.setData("application/x-ladybird-tab-drag", QByteArray(reinterpret_cast<char const*>(bytes.data()), static_cast<qsizetype>(bytes.size())));
        return target.dispatch_native_drag_payload(source, mime, global_position, item, true);
    }
};

static void log_harness_stage(char const* message)
{
    std::fprintf(stderr, "[tabs-harness] %s\n", message);
    std::fflush(stderr);
}

static void log_harness_iteration(char const* phase, size_t iteration)
{
    std::fprintf(stderr, "[tabs-harness] %s iteration %zu\n", phase, iteration);
    std::fflush(stderr);
}

class BrowserWindowTabTestHarness {
public:
    static void run(BrowserWindow& window)
    {
        if (qEnvironmentVariable("LADYBIRD_TAB_HARNESS_MODE") == QStringLiteral("row-order-only")) {
            auto original = Application::settings().tab_settings();
            auto settings = original;
            settings.new_tab_position = WebView::NewTabPosition::AfterRelated;
            settings.activate_related_tab_on_close = true;
            settings.close_tab_activation_policy = WebView::CloseTabActivationPolicy::RecentlyUsed;
            settings.cycle_order = WebView::TabCycleOrder::RecentlyUsed;
            settings.show_tab_cycler = false;
            Application::settings().set_tab_settings(settings);
            auto add = [&] {
                return window.new_tab_from_url(URL::about_blank(), Web::HTML::ActivateTab::Yes, BrowserWindow::TabLocation::end()).logical_tab_id();
            };
            auto a1 = add();
            auto a2 = add();
            auto b1 = add();
            auto b2 = add();
            auto group_a = MUST(window.create_stack_from_tabs({ a1, a2 }, "A"_string));
            auto group_b = MUST(window.create_stack_from_tabs({ b1, b2 }, "B"_string));
            VERIFY(window.activate_logical_tab(a1));
            VERIFY(window.new_tab_row_index(group_a) == 1);
            VERIFY(window.new_tab_row_index(group_b) == 2);
            auto outer = window.resolve_tab_insertion_placement(BrowserWindow::TabLocation::root_row(), Web::HTML::ActivateTab::Yes);
            VERIFY(!outer.parent_stack.has_value());
            auto roots = window.session().tab_model().children(window.m_logical_window_id);
            VERIFY(outer.sibling_index == roots.find_first_index(WebView::ModelItemId::stack(group_a)).value() + 1);
            VERIFY(window.activate_logical_tab(b1));
            VERIFY(window.activate_logical_tab(a2));
            window.m_opener_by_tab.set(a2, b1);
            window.begin_tab_cycler(1);
            VERIFY(window.m_tab_cycler_current == b1);
            window.advance_tab_cycler(-1);
            VERIFY(window.m_tab_cycler_current == a2);
            window.finish_tab_cycler(false);
            VERIFY(window.ordered_tab_ids(true).first() == a2);
            VERIFY(window.definitely_close_tab(window.current_tab_index()));
            VERIFY(window.current_tab() && window.current_tab()->logical_tab_id() == a1);
            Application::settings().set_tab_settings(original);
            outln("PASS: row placement, frozen interleaved MRU, cancellation and sibling close return.");
            return;
        }
        if (qEnvironmentVariable("LADYBIRD_TAB_HARNESS_MODE") == QStringLiteral("stack-search-only")) {
            auto native_x11 = qEnvironmentVariable("LADYBIRD_TAB_STACK_SEARCH_NATIVE_X11") == QStringLiteral("1");
            log_harness_stage(native_x11 ? "running isolated X11 stack-search menu-key mode" : "running isolated mixed-input stack-search mode");
            verify_search_existing_stack(window);
            if (native_x11)
                outln("PASS: native X11 menu, dialog, and result input selected the searched stack; cancellation and stale-target safety passed with dormant source state unchanged.");
            else
                outln("PASS: keyboard menu route searched stacks beyond the initial list with pointer result selection, preserved cancellation and stale-target safety, and left dormant source lifecycle/selection unchanged.");
            return;
        }
        if (qEnvironmentVariable("LADYBIRD_TAB_HARNESS_MODE") == QStringLiteral("presentation-performance-only")) {
            log_harness_stage("running isolated 3,000-tab presentation measurements");
            verify_presentation_performance_only(window);
            outln("PASS: isolated 3,000-tab flat/stack presentation measurements retained one host, exact active-load overlap, and zero dormant requests.");
            return;
        }
        if (qEnvironmentVariable("LADYBIRD_TAB_HARNESS_MODE") == QStringLiteral("site-customization-only")) {
            log_harness_stage("checking host-specific customization through native navigation and the manager WebUI");
            verify_site_customization(window);
            outln("PASS: exact-host site exclusions updated UserCSS live and affected userscripts only on matching browser-owned navigations across two loopback hostnames.");
            return;
        }
        if (qEnvironmentVariable("LADYBIRD_TAB_HARNESS_MODE") == QStringLiteral("owned-navigation-only")) {
            log_harness_stage("running real browser-owned navigation/body integration mode");
            verify_owned_navigation_only(window);
            outln("PASS: real UI URL navigations preserved owned request/server/body association; legacy redirects/retries/script/private paths did not gain an owner, and native downloads completed after source close.");
            return;
        }
        if (qEnvironmentVariable("LADYBIRD_TAB_HARNESS_MODE") == QStringLiteral("hibernation-prepare-only")) {
            log_harness_stage("running tagged hibernation prepare/abort process-state mode");
            verify_hibernation_prepare_abort(window);
            outln("PASS: clean and form-control tagged prepare requests reached an OS-observed stop and exact abort/resume acknowledgement; early abort completed its late-stop handshake; no candidate or tab lifecycle was published.");
            return;
        }
        if (qEnvironmentVariable("LADYBIRD_TAB_HARNESS_MODE") == QStringLiteral("window-transfer-only")) {
            log_harness_stage("running same-session window transfer mode");
            verify_move_to_existing_window(window);
            verify_native_window_drag_transfer(window);
            outln("PASS: tab context menu and native MIME-drop routes transfer same-session dormant/live root tabs, preserve host identity, and reject stale/private/closed owners.");
            return;
        }
        if (qEnvironmentVariable("LADYBIRD_TAB_HARNESS_MODE") == QStringLiteral("root-stack-transfer-restart-write")) {
            log_harness_stage("writing root-stack transfer restart expectation");
            verify_native_window_drag_transfer(window, true);
            outln("PASS: nested root-stack transfer committed with the existing live host and dormant descendants for restart verification.");
            return;
        }
        if (qEnvironmentVariable("LADYBIRD_TAB_HARNESS_MODE") == QStringLiteral("root-stack-transfer-restart-verify")) {
            log_harness_stage("verifying nested root-stack transfer after process restart");
            verify_root_stack_transfer_after_restart(window);
            outln("PASS: nested root-stack ownership/order, active selection, and lazy live/dormant restoration survived a same-profile restart.");
            return;
        }
        if (qEnvironmentVariable("LADYBIRD_TAB_HARNESS_MODE") == QStringLiteral("root-stack-transfer-scale-write")) {
            log_harness_stage("transferring a 3,000-leaf nested root stack with rollback and timing checks");
            verify_root_stack_transfer_scale(window);
            outln("PASS: 3,000 dormant nested stack leaves transferred atomically with exact persistence and no dormant host loads.");
            return;
        }
        if (qEnvironmentVariable("LADYBIRD_TAB_HARNESS_MODE") == QStringLiteral("root-stack-transfer-scale-verify")) {
            log_harness_stage("verifying 3,000-leaf root-stack transfer after process restart");
            verify_root_stack_transfer_scale_after_restart(window);
            outln("PASS: 3,000-leaf nested root-stack topology, ownership, and dormant lifecycle survived same-profile restart.");
            return;
        }
        if (qEnvironmentVariable("LADYBIRD_TAB_HARNESS_MODE") == QStringLiteral("copy-stack-urls-only")) {
            log_harness_stage("running isolated Copy Stack URLs mode");
            verify_copy_stack_urls_only(window);
            outln("PASS: Copy Stack URLs preserved ordered duplicate nested URLs, rejected a stale stack, and left hosts and tab lifecycle unchanged.");
            return;
        }
        if (qEnvironmentVariable("LADYBIRD_TAB_HARNESS_MODE") == QStringLiteral("bookmark-import-scale-write")) {
            log_harness_stage("running direct BrowserWindow 3,000-leaf bookmark-folder import in foreground and background modes");
            verify_bookmark_import_scale(window);
            write_bookmark_import_restart_expectation(window);
            outln("PASS: direct BrowserWindow imports created exact ordered 3,000-leaf background/foreground stacks with 0/1 added hosts; restart expectation recorded.");
            return;
        }
        if (qEnvironmentVariable("LADYBIRD_TAB_HARNESS_MODE") == QStringLiteral("bookmark-import-scale-verify")) {
            log_harness_stage("verifying 3,000-leaf bookmark-folder imports after same-profile restart");
            verify_bookmark_import_after_restart(window);
            auto* active_tab = window.current_tab();
            VERIFY(active_tab);
            pump_until([&] { return active_tab->is_loaded() && !active_tab->is_loading(); }, std::chrono::seconds(30));
            outln("PASS: 3,000-leaf bookmark stack identities, hierarchy, order, and dormant lifecycle survived same-profile restart.");
            return;
        }
        if (qEnvironmentVariable("LADYBIRD_TAB_HARNESS_MODE") == QStringLiteral("keyboard-context-menu-only")) {
            log_harness_stage("running keyboard context menu mode");
            verify_keyboard_context_menu_only(window);
            outln("PASS: keyboard context menu opened the focused projected stack menu and copied its URLs without activation or host/lifecycle changes.");
            return;
        }
        if (qEnvironmentVariable("LADYBIRD_TAB_HARNESS_MODE") == QStringLiteral("keyboard-reorder-only")) {
            log_harness_stage("running same-parent keyboard reorder mode");
            verify_keyboard_reorder_only(window);
            outln("PASS: keyboard reorder moved one dormant sibling in the real tab strip and preserved active/selected tabs, hosts and lifecycle.");
            return;
        }
        if (qEnvironmentVariable("LADYBIRD_TAB_HARNESS_MODE") == QStringLiteral("keyboard-reorder-restart-write")) {
            log_harness_stage("writing same-parent keyboard reorder restart expectation");
            verify_keyboard_reorder_only(window);
            write_keyboard_reorder_restart_expectation(window);
            outln("PASS: focused keyboard reorder preserved active/selected tabs, hosts and lifecycle, then persisted exact topology for restart verification.");
            return;
        }
        if (qEnvironmentVariable("LADYBIRD_TAB_HARNESS_MODE") == QStringLiteral("keyboard-reorder-restart-verify")) {
            log_harness_stage("verifying same-parent keyboard reorder after restart");
            verify_keyboard_reorder_after_restart(window);
            outln("PASS: keyboard-reordered root and nested sibling order, selection, and dormant restoration survived same-profile restart.");
            return;
        }
        if (qEnvironmentVariable("LADYBIRD_TAB_HARNESS_MODE") == QStringLiteral("keyboard-collapse-restart-write")) {
            log_harness_stage("creating a small stack for keyboard-collapse restart coverage");
            auto stack_id = create_keyboard_collapse_restart_stack(window);
            auto collapsed = collapse_stack_by_keyboard(window, stack_id);
            VERIFY(collapsed);
            verify_window_scoped_bulk_collapse(window, stack_id);
            write_stack_selection_restart_expectation(window, stack_id, collapsed);
            outln("PASS: focused Space collapsed an accordion stack and scheduled the coalesced snapshot write; window-scoped Collapse All and Expand All persisted once per change.");
            return;
        }
        if (qEnvironmentVariable("LADYBIRD_TAB_HARNESS_MODE") == QStringLiteral("bulk-collapse-window-scope-only")) {
            log_harness_stage("checking bulk collapse scope across nested and foreign-window stacks");
            verify_bulk_collapse_window_scope_only(window);
            outln("PASS: real Collapse All and Expand All menu actions changed nested stacks only in the invoking window and preserved tab/host/lifecycle state.");
            return;
        }
        if (qEnvironmentVariable("LADYBIRD_TAB_HARNESS_MODE") == QStringLiteral("keyboard-collapse-restart-verify")) {
            log_harness_stage("verifying keyboard-collapsed stack after browser restart");
            verify_stack_selection_after_restart(window);
            outln("PASS: keyboard and window-scoped collapsed stack state with exact children survived an isolated BrowserWindow process restart.");
            return;
        }
        if (qEnvironmentVariable("LADYBIRD_TAB_HARNESS_MODE") == QStringLiteral("snapshot-navigation-only")) {
            log_harness_stage("running snapshot-navigation-only mode");
            verify_snapshot_during_navigation(window);
            outln("PASS: new-tab snapshots remain valid while navigation is pending, update after commit, and preserve the actual committed URL after cancellation.");
            return;
        }
        if (qEnvironmentVariable("LADYBIRD_TAB_HARNESS_MODE") == QStringLiteral("identity-menu-only")) {
            log_harness_stage("running identity-menu-only mode");
            verify_identity_profile_menu(window);
            outln("PASS: normal/private identity profile menus refreshed by session, and stale actions warned without changing the tab override.");
            return;
        }
        if (qEnvironmentVariable("LADYBIRD_TAB_HARNESS_MODE") == QStringLiteral("private-google-identity-import-only")) {
            log_harness_stage("running private Google identity import mode");
            verify_private_google_identity_import(window);
            outln("PASS: Google identity import through the real private about:identity UI changed only the private session policy.");
            return;
        }
        if (qEnvironmentVariable("LADYBIRD_TAB_HARNESS_MODE") == QStringLiteral("private-dashboard-only")) {
            log_harness_stage("running private-dashboard-only mode");
            verify_private_dashboard(window);
            outln("PASS: private dashboard CAS conflict, stack summaries, activation and normal-session isolation verified through the live WebUI bridge.");
            return;
        }
        if (qEnvironmentVariable("LADYBIRD_TAB_HARNESS_MODE") == QStringLiteral("temporary-dynamic-rules-only")) {
            log_harness_stage("running normal/private temporary dynamic-rule WebUI isolation mode");
            verify_temporary_dynamic_rules(window);
            outln("PASS: temporary dynamic rules stayed within their originating session, private permanent save was rejected, revert restored the current base, and temporary-only status stayed session-scoped.");
            return;
        }
        if (qEnvironmentVariable("LADYBIRD_TAB_HARNESS_MODE") == QStringLiteral("customization-menu-only")) {
            log_harness_stage("running customization-menu-only mode");
            verify_customization_menu(window);
            verify_gm_menu_commands(window, "normal"sv);
            auto* normal_tab = window.current_tab();
            VERIFY(normal_tab);
            Vector<URL::URL> initial_urls;
            initial_urls.append(URL::about_blank());
            auto& private_window = Application::the().new_window(initial_urls, {}, BrowserWindow::IsPopupWindow::No, WebView::IsPrivate::Yes, nullptr, {}, ShowWindow::No);
            ScopeGuard destroy_private_window = [&] {
                Application::the().set_active_window(window);
                delete &private_window;
            };
            VERIFY(private_window.is_private() == WebView::IsPrivate::Yes);
            verify_customization_menu(private_window);
            verify_gm_menu_commands(private_window, "private"sv);
            auto* private_tab = private_window.current_tab();
            VERIFY(private_tab);

            // Exporting a stack is an explicit user action, so the browser's
            // shared profile bookmark store follows the existing private-window
            // bookmark convention. No private page loads are triggered by it.
            auto private_stack_id = MUST(private_window.create_stack_for_tab(private_tab->logical_tab_id(), "Private bookmark export"_string));
            auto& shared_bookmarks = WebView::Application::bookmark_store();
            auto old_bookmark_count = shared_bookmarks.root_items().size();
            auto old_private_hosts = private_window.session().tab_host_registry().host_count();
            auto old_private_active = private_window.session().tab_model().active_tab(private_window.m_logical_window_id);
            Application::the().set_active_window(private_window);
            activate_bookmark_stack_as_folder(private_window, private_stack_id, [](BookmarkDialog& dialog) {
                auto* title = dialog.findChild<QLineEdit*>();
                VERIFY(title);
                title->setText("Explicit private stack export");
            });
            Application::the().set_active_window(window);
            VERIFY(shared_bookmarks.root_items().size() == old_bookmark_count + 1);
            auto const& exported_private_folder = shared_bookmarks.root_items().last();
            VERIFY(exported_private_folder.is_folder());
            VERIFY(exported_private_folder.folder().title == "Explicit private stack export"sv);
            VERIFY(exported_private_folder.folder().children.size() == 1);
            VERIFY(exported_private_folder.folder().children[0].bookmark().url == private_tab->url());
            VERIFY(private_window.session().tab_host_registry().host_count() == old_private_hosts);
            VERIFY(private_window.session().tab_model().active_tab(private_window.m_logical_window_id) == old_private_active);
            shared_bookmarks.remove_item(exported_private_folder.id);

            install_value_inspector_fixture(window.session(), "normal-only"sv, "\"normal-session-value\""sv);
            install_value_inspector_fixture(private_window.session(), "private-only"sv, "\"private-session-value\""sv);
            verify_value_inspector_session(*normal_tab, false);
            verify_value_inspector_session(*private_tab, true);

            outln("PASS: customization menu actions open about:customization in the invoking normal/private window session. GM command actions run only for the active session/page and stale actions fail closed. The stored-values inspector also isolates equal script IDs across sessions without exposing values in logs.");
            return;
        }
        if (qEnvironmentVariable("LADYBIRD_TAB_HARNESS_MODE") == QStringLiteral("stack-restart-only")) {
            log_harness_stage("verifying stack selection after browser restart");
            verify_stack_selection_after_restart(window);
            outln("PASS: selected-tab stack hierarchy, child order and keyboard-collapsed state survived a real BrowserWindow process restart.");
            verify_bookmark_import_after_restart(window);
            outln("PASS: bookmark-folder imported hierarchy, stable IDs, duplicate URLs, empty stacks, and active/selected state survived a real BrowserWindow process restart.");
            return;
        }

        log_harness_stage("entered harness");
        window.m_tabs_container->ensurePolished();
        QApplication::processEvents();
        auto& model = window.session().tab_model();
        auto& registry = window.session().tab_host_registry();
        VERIFY(window.tab_count() == 3000);
        VERIFY(window.m_tabs_container->count() == 3000);
        VERIFY(window.m_tabs_container->live_host_count() == 1);
        VERIFY(registry.host_count() == 1);
        VERIFY(model.lifecycle_counts().logical_tab_count == 3000);
        VERIFY(model.lifecycle_counts().dormant_tab_count == 2999);
        log_harness_stage("verified restored model and single host");

        auto stack_id = first_stack(model, window.m_logical_window_id);
        verify_large_multi_selection_cycle(window, stack_id);
        if (!stack_id.has_value()) {
            Vector<WebView::SessionTabId> initial_stack_tabs;
            for (auto item : model.children(window.m_logical_window_id)) {
                if (item.kind != WebView::ModelItemId::Kind::Tab)
                    continue;
                auto const* record = model.tab(item.value);
                if (!record || record->pinned || record->lifecycle != WebView::TabLifecycle::Dormant)
                    continue;
                initial_stack_tabs.append(record->id);
                if (initial_stack_tabs.size() == 2)
                    break;
            }
            VERIFY(initial_stack_tabs.size() == 2u);
            auto created = window.create_stack_from_tabs(AK::move(initial_stack_tabs), "Harness stack"_string);
            VERIFY(!created.is_error());
            stack_id = created.release_value();
        }
        VERIFY(stack_id.has_value());
        verify_stack_color_menu(window, *stack_id);
        log_harness_stage("resolved test stack");
        log_harness_stage("starting multi-selection stack creation checks");
        auto multi_selection_stack = verify_multi_selection_stack_creation(window, *stack_id);
        log_harness_stage("completed multi-selection stack creation checks");

        log_harness_stage("starting stationary pointer dwell-to-group check");
        verify_dormant_pointer_dwell_grouping(window, multi_selection_stack);
        log_harness_stage("completed stationary pointer dwell-to-group check");

        log_harness_stage("starting multi-selection group drop check");
        verify_multi_selection_group_drop(window);
        log_harness_stage("completed multi-selection group drop check");

        window.m_tabs_container->set_mode(TabStackStrip::Mode::Horizontal);
        auto stack_leaf = first_leaf(model, multi_selection_stack);
        VERIFY(stack_leaf.has_value());
        window.m_tabs_container->tab_strip().set_current_tab(*stack_leaf);
        QApplication::processEvents();
        auto& strip = window.m_tabs_container->tab_strip();
        auto& primary = strip.primary_strip();
        auto& secondary = strip.secondary_strip();
        VERIFY(primary.projection_count() > 0);
        VERIFY(secondary.projection_count() > 0);
        report_projection("horizontal root strip"sv, primary, TabStripView::Axis::Horizontal);
        report_projection("horizontal secondary stack strip"sv, secondary, TabStripView::Axis::Horizontal);
        log_harness_stage("starting dormant drag regression");
        verify_dormant_drag_reorder(window);
        log_harness_stage("completed dormant drag regression");
        save_screenshots(window);
        wait_for_live_pages_to_settle(window);

        log_harness_stage("starting root horizontal scroll measurements");
        auto primary_scroll = measure_scroll_repaint(primary, TabStripView::Axis::Horizontal, 60);
        log_harness_stage("completed root horizontal scroll measurements");
        auto secondary_scroll = measure_scroll_repaint(secondary, TabStripView::Axis::Horizontal, 60);
        log_harness_stage("completed secondary horizontal scroll measurements");
        VERIFY(window.tab_count() == 3000);
        VERIFY(window.m_tabs_container->live_host_count() == 1);
        VERIFY(registry.host_count() == 1);
        VERIFY(model.lifecycle_counts().dormant_tab_count == 2999);

        window.m_tabs_container->set_mode(TabStackStrip::Mode::Vertical);
        QApplication::processEvents();
        report_projection("vertical tree strip"sv, primary, TabStripView::Axis::Vertical);
        log_harness_stage("starting vertical scroll measurements");
        auto vertical_scroll = measure_scroll_repaint(primary, TabStripView::Axis::Vertical, 60);
        log_harness_stage("completed vertical scroll measurements");
        window.m_tabs_container->set_mode(TabStackStrip::Mode::Horizontal);
        QApplication::processEvents();

        log_harness_stage("starting collapse/expand menu measurements");
        auto collapse_times = measure_collapse_expand(window, *stack_id, 30);
        log_harness_stage("completed collapse/expand menu measurements");
        VERIFY(window.tab_count() == 3000);
        VERIFY(window.m_tabs_container->live_host_count() == 1);
        VERIFY(registry.host_count() == 1);
        VERIFY(model.lifecycle_counts().dormant_tab_count == 2999);

        log_harness_stage("starting close submenu check");
        verify_close_submenu(window);
        log_harness_stage("completed close submenu check");
        log_harness_stage("starting context menu dismiss measurements");
        measure_dismiss_menus(window, *stack_id, 30);
        log_harness_stage("completed context menu dismiss measurements");
        log_harness_stage("starting removed menu target check");
        verify_removed_target_is_safe(window, *stack_id);
        log_harness_stage("completed removed menu target check");

        auto host_count_before_background = registry.host_count();
        auto active_before_background = model.active_tab(window.m_logical_window_id);
        log_harness_stage("starting normal background tab creation");
        auto background = window.create_tab_in_stack(*stack_id, false);
        VERIFY(!background.is_error());
        VERIFY(registry.host_count() == host_count_before_background + 1);
        VERIFY(window.m_tabs_container->live_host_count() == 2);
        VERIFY(model.tab(background.value())->lifecycle == WebView::TabLifecycle::Live);
        VERIFY(model.active_tab(window.m_logical_window_id) == active_before_background);

        log_harness_stage("starting normal foreground tab creation");
        auto foreground = window.create_tab_in_stack(*stack_id, true);
        VERIFY(!foreground.is_error());
        VERIFY(registry.host_count() == host_count_before_background + 2);
        VERIFY(window.m_tabs_container->live_host_count() == 3);
        VERIFY(model.lifecycle_counts().live_tab_count == 3);
        VERIFY(model.active_tab(window.m_logical_window_id) == foreground.value());

        log_harness_stage("starting bookmark import integration checks");
        verify_bookmark_stack_imports(window);
        log_harness_stage("completed bookmark import integration checks");

        log_harness_stage("starting 1,000-leaf folder stack checks");
        verify_thousand_leaf_folder_stacks(window);
        log_harness_stage("waiting for post-import live-page quiescence before presentation measurements");
        wait_for_live_pages_to_settle(window);
        log_harness_stage("starting stack presentation checks");
        auto presentation_samples = measure_stack_presentations(window, *stack_id);
        log_harness_stage("starting dormant scheduler and snapshot checks");
        verify_scheduler_and_snapshot_costs(window);

        report_percentiles("horizontal root strip scroll/repaint"sv, primary_scroll, 16.7, 33.3);
        report_percentiles("horizontal secondary stack scroll/repaint"sv, secondary_scroll, 16.7, 33.3);
        report_percentiles("vertical tree scroll/repaint"sv, vertical_scroll, 16.7, 33.3);
        report_percentiles("stack collapse/expand"sv, collapse_times, 100.0, {});
        report_percentiles("accordion root strip scroll/repaint"sv, presentation_samples.accordion, 16.7, 33.3);
        report_percentiles("compact root strip scroll/repaint"sv, presentation_samples.compact, 16.7, 33.3);
        report_percentiles("compact stack popup list scroll/repaint"sv, presentation_samples.popup, 16.7, 33.3);
        report_percentiles("compact stack popup open"sv, presentation_samples.popup_open, 100.0, {});
        log_harness_stage("starting identity profile menu interaction checks");
        verify_identity_profile_menu(window);
        log_harness_stage("completed identity profile menu interaction checks");
        log_harness_stage("starting searched stack target checks");
        verify_search_existing_stack(window);
        log_harness_stage("completed searched stack target checks");
        auto keyboard_collapsed = collapse_stack_by_keyboard(window, multi_selection_stack);
        write_stack_selection_restart_expectation(window, multi_selection_stack, keyboard_collapsed);
        write_bookmark_import_restart_expectation(window);
        outln("PASS: production BrowserWindow restored 3,000 logical leaves with one initial host; an ordinary background stack tab added one non-selected live host, and a foreground stack tab added another. Measurements are event/render work, not display vsync FPS.");
    }

private:
    using Clock = std::chrono::steady_clock;

    static URL::URL owned_navigation_url(StringView path)
    {
        auto prefix = qEnvironmentVariable("LADYBIRD_TAB_IMPORT_URL_PREFIX");
        auto imports_suffix = prefix.indexOf(QStringLiteral("/imports/"));
        VERIFY(imports_suffix >= 0);
        prefix.truncate(imports_suffix);
        auto url_bytes = (prefix + QStringLiteral("/owned-nav/") + qstring_from_ak_string(path)).toUtf8();
        auto url = URL::Parser::basic_parse(StringView { url_bytes.constData(), static_cast<size_t>(url_bytes.size()) });
        VERIFY(url.has_value());
        return url.release_value();
    }

    static URL::URL owned_navigation_cross_site_url(StringView path)
    {
        auto prefix = qEnvironmentVariable("LADYBIRD_TAB_IMPORT_URL_PREFIX");
        auto imports_suffix = prefix.indexOf(QStringLiteral("/imports/"));
        VERIFY(imports_suffix >= 0);
        prefix.truncate(imports_suffix);
        prefix.replace(QStringLiteral("127.0.0.1"), QStringLiteral("localhost"));
        auto url_bytes = (prefix + QStringLiteral("/owned-nav/") + qstring_from_ak_string(path)).toUtf8();
        auto url = URL::Parser::basic_parse(StringView { url_bytes.constData(), static_cast<size_t>(url_bytes.size()) });
        VERIFY(url.has_value());
        return url.release_value();
    }

    static URL::URL hibernation_prepare_url(StringView path, bool use_localhost)
    {
        auto prefix = qEnvironmentVariable("LADYBIRD_TAB_HIBERNATION_PREPARE_URL_PREFIX");
        VERIFY(!prefix.isEmpty());
        if (use_localhost)
            prefix.replace(QStringLiteral("127.0.0.1"), QStringLiteral("localhost"));
        auto url_bytes = (prefix + qstring_from_ak_string(path)).toUtf8();
        auto url = URL::Parser::basic_parse(StringView { url_bytes.constData(), static_cast<size_t>(url_bytes.size()) });
        VERIFY(url.has_value());
        return url.release_value();
    }

    template<typename Predicate>
    static bool wait_without_assertion(Predicate&& predicate, std::chrono::milliseconds timeout)
    {
        auto deadline = Clock::now() + timeout;
        while (Clock::now() < deadline) {
            QApplication::processEvents();
            if (predicate())
                return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        QApplication::processEvents();
        return predicate();
    }

    static bool same_lifecycle_counts(WebView::TabLifecycleCounts const& left, WebView::TabLifecycleCounts const& right)
    {
        return left.logical_tab_count == right.logical_tab_count
            && left.dormant_tab_count == right.dormant_tab_count
            && left.loading_tab_count == right.loading_tab_count
            && left.live_tab_count == right.live_tab_count
            && left.hibernating_tab_count == right.hibernating_tab_count
            && left.hibernated_tab_count == right.hibernated_tab_count
            && left.failed_tab_count == right.failed_tab_count
            && left.stack_count == right.stack_count;
    }

    static bool same_optional_snapshot(Optional<String> const& left, Optional<String> const& right)
    {
        if (left.has_value() != right.has_value())
            return false;
        return !left.has_value() || left.value() == right.value();
    }

    static void verify_hibernation_prepare_abort(BrowserWindow& window)
    {
#if defined(AK_OS_LINUX)
        using namespace std::chrono_literals;

        auto& model = window.session().tab_model();
        auto& registry = window.session().tab_host_registry();
        auto& store = *window.session().session_store;
        auto& process_manager = WebView::Application::process_manager();

        Vector<u64> observed_child_ids;
        auto run_case = [&](StringView route, bool use_localhost, bool mutate_form, bool abort_immediately, bool expect_capture) {
            auto* tab = window.current_tab();
            VERIFY(tab);
            if (!tab->is_loaded())
                tab->ensure_loaded();

            auto url = hibernation_prepare_url(route, use_localhost);
            tab->navigate(url);
            auto ready_title = qstring_from_ak_string(MUST(String::formatted("hibernation-{}-ready", route)));
            VERIFY(wait_without_assertion([&] {
                return tab->is_loaded() && !tab->is_loading() && tab->view().url() == url && tab->title() == ready_title;
            }, 20s));

            tab->view().run_javascript(R"JS(
                window.__hibernationPrepareHeartbeat = 0;
                window.__hibernationPrepareReportPhase = '';
                window.__hibernationPrepareTimer = setInterval(() => {
                    ++window.__hibernationPrepareHeartbeat;
                    if (window.__hibernationPrepareReportPhase) {
                        document.title = window.__hibernationPrepareReportPhase + ':' + window.__hibernationPrepareHeartbeat;
                        window.__hibernationPrepareReportPhase = '';
                    }
                }, 25);
                window.scrollTo(0, 128);
                document.title = 'hibernation-scroll-ready';
            )JS"_string);
            VERIFY(wait_without_assertion([&] { return tab->title() == QStringLiteral("hibernation-scroll-ready"); }, 5s));
            if (mutate_form) {
                tab->view().run_javascript("document.querySelector('#prepared-control').value = 'changed'; document.title = 'hibernation-form-ready';"_string);
                VERIFY(wait_without_assertion([&] { return tab->title() == QStringLiteral("hibernation-form-ready"); }, 5s));
            }
            auto read_heartbeat_report = [&](QStringView phase) -> Optional<u64> {
                auto title = tab->title();
                auto prefix = phase.toString() + QStringLiteral(":");
                if (!title.startsWith(prefix))
                    return {};
                bool parsed = false;
                auto value = title.mid(prefix.size()).toULongLong(&parsed);
                if (!parsed)
                    return {};
                return static_cast<u64>(value);
            };
            auto before_phase = QStringLiteral("hibernation-before");
            tab->view().run_javascript("window.__hibernationPrepareReportPhase = 'hibernation-before';"_string);
            VERIFY(wait_without_assertion([&] {
                auto const* current_record = model.tab(tab->logical_tab_id());
                return read_heartbeat_report(before_phase).has_value()
                    && current_record && current_record->title == ak_string_from_qstring(tab->title());
            }, 5s));
            auto before_heartbeat = *read_heartbeat_report(before_phase);
            VERIFY(before_heartbeat >= 1);

            // Persist setup metadata before measuring the prepare/abort interval. The operation itself must not
            // publish a model revision, candidate row, or different ordinary topology snapshot.
            window.flush_tab_model_snapshot();
            auto tab_id = tab->logical_tab_id();
            auto const* record = model.tab(tab_id);
            VERIFY(record && record->lifecycle == WebView::TabLifecycle::Live && record->generation > 0);
            auto record_before = *record;
            auto model_revision_before = model.revision();
            auto lifecycle_before = model.lifecycle_counts();
            auto active_before = model.active_tab(record->window_id);
            auto selected_before = model.selected_tab(record->window_id);
            auto host_count_before = registry.host_count();
            auto stored_snapshot_before_result = store.load_tab_model_snapshot(record->window_id);
            VERIFY(!stored_snapshot_before_result.is_error());
            auto stored_snapshot_before = stored_snapshot_before_result.release_value();
            VERIFY(stored_snapshot_before.has_value());
            auto candidates_before_result = store.hibernation_candidates();
            VERIFY(!candidates_before_result.is_error() && candidates_before_result.value().is_empty());

            auto& page = tab->view().page();
            auto& client = page.client();
            VERIFY(client.is_open());
            VERIFY(page.is_open());
            VERIFY(page.id().value() > 0);
            VERIFY(page.traversable().id() == tab->view().traversable().id());
            auto& traversable = tab->view().traversable();
            auto active_entry = traversable.active_session_history_entry();
            VERIFY(active_entry);
            auto entry_identity = active_entry->identity();
            auto document_id = traversable.active_document().id();
            VERIFY(document_id.namespace_id != 0 && document_id.local_id != 0);

            size_t open_page_count = 0;
            bool exact_page_is_open = false;
            client.for_each_page([&](WebView::WebContentPage& candidate) {
                if (!candidate.is_open())
                    return IterationDecision::Continue;
                ++open_page_count;
                exact_page_is_open |= &candidate == &page && candidate.id() == page.id();
                return IterationDecision::Continue;
            });
            VERIFY(open_page_count == 1 && exact_page_is_open);

            WebView::ChildIdentity child { client.child_id(), client.pid() };
            VERIFY(child.child_id != 0 && child.pid > 0);
            VERIFY(!any_of(observed_child_ids, [&](u64 previous) { return previous == child.child_id; }));
            auto managed_process = process_manager.find_child(child.child_id);
            VERIFY(managed_process.has_value());
            VERIFY(managed_process->pid() == child.pid && managed_process->type() == WebView::ProcessType::WebContent);
            auto managed_client = managed_process->client<WebView::WebContentClient>();
            VERIFY(managed_client && managed_client.ptr() == &client);

            auto pinned_identity = process_manager.pinned_identity_for_child(child);
            VERIFY(pinned_identity.identity.has_value());
            auto recovery_handle_result = WebView::HibernationProcessHandle::probe(*pinned_identity.identity);
            VERIFY(!recovery_handle_result.is_error() && recovery_handle_result.value().has_value());
            auto recovery_handle = recovery_handle_result.release_value().release_value();
            VERIFY(recovery_handle.identity() == *pinned_identity.identity);

            auto ticket_result = process_manager.reserve_hibernation_operation(child, observed_child_ids.size() + 1);
            VERIFY(!ticket_result.is_error());
            auto ticket = ticket_result.release_value();
            bool prepared_reply_received = false;
            bool prepared_captured = false;
            bool prepared_identity_matches = false;
            bool prepared_scroll_matches = false;
            bool prepared_activity_matches = false;
            bool prepared_form_state_matches = false;
            bool resume_ack_received = false;
            bool resume_ack_succeeded = false;

            auto cleanup_failed_operation = [&]() -> bool {
                auto phase = process_manager.hibernation_operation_phase(ticket);
                if (!phase.has_value())
                    return false;
                if (phase.value() != WebView::HibernationOperationPhase::AbortResumed
                    && phase.value() != WebView::HibernationOperationPhase::Terminal
                    && phase.value() != WebView::HibernationOperationPhase::Committed) {
                    (void)process_manager.request_hibernation_abort(ticket);
                }
                bool safe_to_finish = wait_without_assertion([&] {
                    auto current_phase = process_manager.hibernation_operation_phase(ticket);
                    return current_phase.has_value()
                        && (current_phase.value() == WebView::HibernationOperationPhase::AbortResumed || current_phase.value() == WebView::HibernationOperationPhase::Terminal);
                }, 5s);
                auto current_phase = process_manager.hibernation_operation_phase(ticket);
                if (!safe_to_finish && current_phase.has_value() && current_phase.value() != WebView::HibernationOperationPhase::Committed) {
                    auto terminate_result = recovery_handle.request_forceful_termination();
                    if (terminate_result.is_error())
                        return false;
                    safe_to_finish = wait_without_assertion([&] {
                        auto phase_after_termination = process_manager.hibernation_operation_phase(ticket);
                        return phase_after_termination.has_value() && phase_after_termination.value() == WebView::HibernationOperationPhase::Terminal;
                    }, 5s);
                }
                current_phase = process_manager.hibernation_operation_phase(ticket);
                if (!safe_to_finish || !current_phase.has_value()
                    || (current_phase.value() != WebView::HibernationOperationPhase::AbortResumed && current_phase.value() != WebView::HibernationOperationPhase::Terminal))
                    return false;
                client.retire_hibernation_prepare(ticket.nonce);
                return !process_manager.finish_hibernation_operation(ticket).is_error();
            };
            auto fail_operation = [&](char const* reason) {
                log_harness_stage(reason);
                VERIFY(cleanup_failed_operation());
                VERIFY_NOT_REACHED();
            };

            if (ticket.identity != recovery_handle.identity())
                fail_operation("reserved operation identity differed from the pinned pre-request process handle");

            auto prepare_result = client.prepare_hibernation(page.id(), record->window_id, tab_id, record->generation, ticket.nonce,
                traversable.id(), document_id, entry_identity,
                [&](WebView::HibernationPrepareReply reply) {
                    prepared_reply_received = true;
                    prepared_captured = reply.captured;
                    if (!reply.captured || !reply.viewport_state.has_value() || reply.activity.frames.size() != 1 || reply.form_state.frames.size() != 1)
                        return;
                    prepared_identity_matches = reply.viewport_state->entry_identity == entry_identity
                        && reply.activity.source_page_id == page.id()
                        && reply.activity.frames[0].identity.page_id == page.id()
                        && reply.activity.frames[0].identity.navigable_id == traversable.id()
                        && reply.activity.frames[0].identity.document_id == document_id
                        && reply.activity.frames[0].identity.history_entry_identity == entry_identity
                        && reply.form_state.frames[0].identity.page_id == page.id()
                        && reply.form_state.frames[0].identity.navigable_id == traversable.id()
                        && reply.form_state.frames[0].identity.document_id == document_id
                        && reply.form_state.frames[0].identity.history_entry_identity == entry_identity;
                    auto scroll = reply.viewport_state->scroll_position_data.viewport_scroll_position;
                    prepared_scroll_matches = scroll.has_value() && scroll->y().to_double() >= 64.0;
                    prepared_activity_matches = reply.activity.frames[0].status == Web::HTML::FormStructureObservation::Status::Complete
                        && reply.activity.frames[0].unsupported_reason == Web::HTML::FormStructureObservation::UnsupportedReason::None
                        && !reply.activity.frames[0].has_dirty_fields;
                    prepared_form_state_matches = reply.form_state.frames[0].status == Web::HTML::FormStructureObservation::Status::Complete
                        && reply.form_state.frames[0].unsupported_reason == Web::HTML::FormStructureObservation::UnsupportedReason::None
                        && reply.form_state.frames[0].controls.size() == (route == "clean"sv ? 1 : 0)
                        && Web::HTML::FormStructureObservation::all_controls_are_default_state(reply.form_state.frames[0].controls);
                },
                [&] {
                    resume_ack_received = true;
                    resume_ack_succeeded = !process_manager.acknowledge_hibernation_resume(ticket).is_error();
                });
            if (prepare_result.is_error())
                fail_operation("tagged prepare request was rejected before completion");
            if (abort_immediately) {
                if (process_manager.request_hibernation_abort(ticket).is_error())
                    fail_operation("early abort request failed");
                auto phase_after_early_abort = process_manager.hibernation_operation_phase(ticket);
                if (!phase_after_early_abort.has_value() || phase_after_early_abort.value() != WebView::HibernationOperationPhase::AbortPending)
                    fail_operation("early abort did not enter AbortPending");
                if (!wait_without_assertion([&] {
                        auto phase = process_manager.hibernation_operation_phase(ticket);
                        return prepared_reply_received && resume_ack_received && phase.has_value() && phase.value() == WebView::HibernationOperationPhase::AbortResumed;
                    }, 15s))
                    fail_operation("early abort did not observe and resume the late stopped child");
                if (prepared_captured != expect_capture)
                    fail_operation("early-abort capture result differed from the clean-root expectation");
            } else {
                if (!wait_without_assertion([&] {
                        auto phase = process_manager.hibernation_operation_phase(ticket);
                        return prepared_reply_received && phase.has_value() && phase.value() == WebView::HibernationOperationPhase::Stopped;
                    }, 15s))
                    fail_operation("prepare did not deliver a reply and exact ProcessManager Stopped observation");
                if (prepared_captured != expect_capture)
                    fail_operation("prepare capture result differed from the clean/form-control expectation");
                if (prepared_captured && (!prepared_identity_matches || !prepared_scroll_matches || !prepared_activity_matches || !prepared_form_state_matches))
                    fail_operation("prepared root state did not retain exact page/history identity, scroll, and complete clean facts");
                auto stopped_phase = process_manager.hibernation_operation_phase(ticket);
                if (!stopped_phase.has_value() || stopped_phase.value() != WebView::HibernationOperationPhase::Stopped)
                    fail_operation("ProcessManager no longer reports the exact child stopped before abort");
                if (process_manager.request_hibernation_abort(ticket).is_error())
                    fail_operation("precommit abort could not continue the exact stopped child");
            }

            if (!wait_without_assertion([&] {
                    auto phase = process_manager.hibernation_operation_phase(ticket);
                    return resume_ack_received && phase.has_value() && phase.value() == WebView::HibernationOperationPhase::AbortResumed;
                }, 15s))
                fail_operation("abort did not receive both WCONTINUED and the exact renderer resume acknowledgement");
            if (!resume_ack_succeeded)
                fail_operation("renderer resume acknowledgement did not match the exact child ticket");
            if (!abort_immediately && prepared_captured != expect_capture)
                fail_operation("prepared capture result changed after stop/resume");
            if (prepared_captured && (!prepared_identity_matches || !prepared_scroll_matches || !prepared_activity_matches || !prepared_form_state_matches))
                fail_operation("prepared root state did not retain exact page/history identity, scroll, and complete clean facts");

            auto post_candidates_result = store.hibernation_candidates();
            auto post_snapshot_result = store.load_tab_model_snapshot(record_before.window_id);
            auto const* record_after = model.tab(tab_id);
            auto active_entry_after = traversable.active_session_history_entry();
            bool operation_unchanged = !post_candidates_result.is_error() && post_candidates_result.value().is_empty()
                && !post_snapshot_result.is_error()
                && same_optional_snapshot(stored_snapshot_before, post_snapshot_result.value())
                && record_after && record_after->window_id == record_before.window_id
                && record_after->url == record_before.url && record_after->generation == record_before.generation
                && record_after->lifecycle == record_before.lifecycle && record_after->parent_stack == record_before.parent_stack
                && record_after->pinned == record_before.pinned && record_after->title == record_before.title
                && model.revision() == model_revision_before
                && same_lifecycle_counts(model.lifecycle_counts(), lifecycle_before)
                && model.active_tab(record_before.window_id) == active_before
                && model.selected_tab(record_before.window_id) == selected_before
                && registry.host_count() == host_count_before && window.tab_host_for_id(tab_id) == tab
                && client.is_open() && page.is_open()
                && tab->view().traversable().id() == traversable.id()
                && traversable.active_document().id() == document_id
                && active_entry_after && active_entry_after->identity() == entry_identity;

            client.retire_hibernation_prepare(ticket.nonce);
            if (process_manager.finish_hibernation_operation(ticket).is_error())
                VERIFY_NOT_REACHED();
            if (!operation_unchanged)
                VERIFY_NOT_REACHED();

            auto after_phase = QStringLiteral("hibernation-after");
            tab->view().run_javascript("window.__hibernationPrepareReportPhase = 'hibernation-after';"_string);
            VERIFY(wait_without_assertion([&] { return read_heartbeat_report(after_phase).has_value(); }, 5s));
            auto after_heartbeat = *read_heartbeat_report(after_phase);
            VERIFY(after_heartbeat > before_heartbeat);
            observed_child_ids.append(child.child_id);

            // This is explicit fixture cleanup after all operation invariants have been checked. Keep one tab
            // materialized in the window, close only the tested source tab, then retire its exact pidfd child.
            auto source_index = window.tab_index(tab);
            VERIFY(source_index >= 0);
            window.open_new_tab();
            auto* next_tab = window.current_tab();
            VERIFY(next_tab && next_tab != tab);
            auto updated_source_index = window.tab_index(tab);
            VERIFY(updated_source_index >= 0);
            VERIFY(window.close_tab(updated_source_index, WebView::SessionStore::KeepForReopening::No));
            if (process_manager.find_child(child.child_id).has_value())
                (void)recovery_handle.request_forceful_termination();
            VERIFY(wait_without_assertion([&] { return !process_manager.find_child(child.child_id).has_value(); }, 10s));
        };

        VERIFY(window.tab_count() == 2);
        run_case("clean"sv, false, false, false, true);
        run_case("form"sv, true, true, false, false);
        run_case("early"sv, true, false, true, true);
        VERIFY(observed_child_ids.size() == 3);
        VERIFY(observed_child_ids[0] != observed_child_ids[1]);
        VERIFY(observed_child_ids[1] != observed_child_ids[2]);
        VERIFY(observed_child_ids[0] != observed_child_ids[2]);
#else
        (void)window;
        VERIFY_NOT_REACHED();
#endif
    }

    static ByteString owned_navigation_body(StringView label, size_t filler_length)
    {
        auto label_ascii = label.to_byte_string();
        auto start = ByteString::formatted("BEGIN_{}:", label_ascii);
        auto end = ByteString::formatted(":END_{}", label_ascii);
        StringBuilder start_marker_builder;
        start_marker_builder.append("<script>addEventListener('DOMContentLoaded',()=>{const s=document.body.textContent;document.title='owned:"sv);
        start_marker_builder.append(label_ascii);
        start_marker_builder.append(":'+s.length+':'+s.slice(0,10)+':'+s.slice(-"sv);
        start_marker_builder.appendff("{}", end.length());
        start_marker_builder.append(")})</script>"sv);
        auto start_marker = start_marker_builder.to_byte_string();
        StringBuilder builder;
        builder.append("<!doctype html><meta charset=utf-8><title>pending</title>"sv);
        builder.append(start_marker);
        builder.append("<body>"sv);
        builder.append(start);
        for (size_t index = 0; index < filler_length; ++index)
            builder.append('x');
        builder.append(end);
        builder.append("</body>"sv);
        return builder.to_byte_string();
    }

    static String owned_navigation_expected_title(StringView label, size_t filler_length)
    {
        auto label_ascii = label.to_byte_string();
        auto start = ByteString::formatted("BEGIN_{}:", label_ascii);
        auto end = ByteString::formatted(":END_{}", label_ascii);
        StringBuilder body_builder;
        body_builder.append(start);
        for (size_t index = 0; index < filler_length; ++index)
            body_builder.append('x');
        body_builder.append(end);
        auto body_text = body_builder.to_byte_string();
        auto prefix = body_text.substring(0, min(body_text.length(), 10));
        auto suffix = body_text.substring(body_text.length() - end.length(), end.length());
        return MUST(String::formatted("owned:{}:{}:{}:{}", label_ascii, body_text.length(), prefix, suffix));
    }

    static WebView::CanonicalDocument& active_document(Tab& tab)
    {
        return tab.view().traversable().active_document();
    }

    static void verify_owned_navigation_owner(Tab& tab, URL::URL const& expected_url, ReadonlyBytes expected_prefix, Optional<u32> expected_status = {})
    {
        auto const& document = active_document(tab);
        auto const& owner_ref = document.browser_owned_navigation();
        VERIFY(owner_ref);
        auto const& owner = *owner_ref;
        VERIFY(owner.has_owned_response());
        VERIFY(owner.request_data().url == expected_url);
        VERIFY(owner.request_server());
        VERIFY(&owner.request_server()->session() == &tab.view().session());
        VERIFY(owner.original_request_id().has_value());
        auto response = owner.response_request();
        VERIFY(response);
        if (expected_status.has_value())
            VERIFY(response->server_response_status_code() == expected_status);
        auto actual_prefix = owner.native_prefix();
        VERIFY(actual_prefix.size() == expected_prefix.size());
        VERIFY(memcmp(actual_prefix.data(), expected_prefix.data(), actual_prefix.size()) == 0);
        if (expected_url == owned_navigation_url("large"sv)) {
            JsonObject header_receipt;
            auto append_header = [&](StringView receipt_name, StringView request_name) {
                auto value = StringView {};
                for (auto const& header : owner.request_data().headers) {
                    if (header.name.equals_ignoring_ascii_case(request_name)) {
                        value = header.value;
                        break;
                    }
                }
                header_receipt.set(receipt_name, value);
            };
            append_header("userAgent"sv, "User-Agent"sv);
            append_header("secFetchDest"sv, "Sec-Fetch-Dest"sv);
            append_header("secFetchMode"sv, "Sec-Fetch-Mode"sv);
            append_header("secFetchSite"sv, "Sec-Fetch-Site"sv);
            append_header("referer"sv, "Referer"sv);
            append_header("origin"sv, "Origin"sv);
            outln("NATIVE_HEADER_RECEIPT {}", header_receipt.serialized());
        }
    }

    static void verify_owned_navigation_metadata_retired(Tab& tab)
    {
        auto const& owner = active_document(tab).browser_owned_navigation();
        VERIFY(owner);
        auto request_id = owner->original_request_id();
        auto server = owner->request_server();
        VERIFY(request_id.has_value() && server);
        auto metadata = server->ui_client().browser_navigation_metadata(request_id.value());
        VERIFY(!metadata.is_error());
        VERIFY(!metadata.value().has_value());
    }

    static void verify_owned_navigation_only(BrowserWindow& window)
    {
        auto* bootstrap_tab = window.current_tab();
        VERIFY(bootstrap_tab);
        auto bootstrap_url = owned_navigation_url("bootstrap"sv);
        bootstrap_tab->navigate(bootstrap_url);
        pump_until([&] { return !bootstrap_tab->is_loading() && bootstrap_tab->url() == bootstrap_url && bootstrap_tab->title() == QStringLiteral("bootstrap-ready"); }, std::chrono::seconds(20));

        auto cache_url = owned_navigation_url("cache"sv);
        constexpr size_t cache_filler_length = 9000;
        auto cache_body = owned_navigation_body("cache"sv, cache_filler_length);
        auto cache_prefix_length = min(static_cast<size_t>(cache_body.length()), 1445);
        auto& cache_streamed_tab = window.new_tab_from_url(cache_url, Web::HTML::ActivateTab::Yes, BrowserWindow::TabLocation::end());
        auto expected_cache_title = qstring_from_ak_string(owned_navigation_expected_title("cache"sv, cache_filler_length));
        pump_until([&] { return !cache_streamed_tab.is_loading() && cache_streamed_tab.view().url() == cache_url && cache_streamed_tab.title() == expected_cache_title; }, std::chrono::seconds(20));
        auto const& streamed_cache_owner = active_document(cache_streamed_tab).browser_owned_navigation();
        VERIFY(streamed_cache_owner);
        VERIFY(!streamed_cache_owner->is_file_backed());
        verify_owned_navigation_owner(cache_streamed_tab, cache_url, ReadonlyBytes { reinterpret_cast<u8 const*>(cache_body.characters()), cache_prefix_length });
        verify_owned_navigation_metadata_retired(cache_streamed_tab);

        auto& cache_file_backed_tab = window.new_tab_from_url(cache_url, Web::HTML::ActivateTab::Yes, BrowserWindow::TabLocation::end());
        pump_until([&] { return !cache_file_backed_tab.is_loading() && cache_file_backed_tab.view().url() == cache_url && cache_file_backed_tab.title() == expected_cache_title; }, std::chrono::seconds(20));
        auto const& file_backed_cache_owner = active_document(cache_file_backed_tab).browser_owned_navigation();
        VERIFY(file_backed_cache_owner);
        VERIFY(file_backed_cache_owner->is_file_backed());
        VERIFY(file_backed_cache_owner->native_prefix().is_empty());
        VERIFY(&cache_streamed_tab != &cache_file_backed_tab);
        VERIFY(active_document(cache_streamed_tab).id() != active_document(cache_file_backed_tab).id());
        verify_owned_navigation_owner(cache_file_backed_tab, cache_url, {});
        verify_owned_navigation_metadata_retired(cache_file_backed_tab);

        auto run_owned_html = [&](StringView path, StringView label, size_t filler, Optional<u32> status = {}) -> Tab& {
            auto url = owned_navigation_url(path);
            auto& tab = window.new_tab_from_url(url, Web::HTML::ActivateTab::Yes, BrowserWindow::TabLocation::end());
            auto expected_title = qstring_from_ak_string(owned_navigation_expected_title(label, filler));
            pump_until([&] { return !tab.is_loading() && tab.view().url() == url && tab.title() == expected_title; }, std::chrono::seconds(20));
            auto body = owned_navigation_body(label, filler);
            auto prefix_length = min(static_cast<size_t>(body.length()), 1445);
            verify_owned_navigation_owner(tab, url, ReadonlyBytes { reinterpret_cast<u8 const*>(body.characters()), prefix_length }, status);
            verify_owned_navigation_metadata_retired(tab);
            return tab;
        };

        auto& large = run_owned_html("large"sv, "large"sv, 4096);
        auto& slow = run_owned_html("slow"sv, "slow"sv, 4096);
        auto& short_page = run_owned_html("short"sv, "short"sv, 8);
        VERIFY(active_document(short_page).browser_owned_navigation()->native_prefix().size() < 1445);

        auto empty_url = owned_navigation_url("empty"sv);
        auto& empty_tab = window.new_tab_from_url(empty_url, Web::HTML::ActivateTab::Yes, BrowserWindow::TabLocation::end());
        auto empty_document_id = active_document(empty_tab).id();
        pump_until([&] { return !empty_tab.is_loading() && empty_tab.view().url() == empty_url; }, std::chrono::seconds(20));
        VERIFY(active_document(empty_tab).id() != empty_document_id);
        VERIFY(active_document(empty_tab).creation_url() == empty_url);
        verify_owned_navigation_owner(empty_tab, empty_url, {});
        verify_owned_navigation_metadata_retired(empty_tab);

        auto& not_found = run_owned_html("404"sv, "not-found"sv, 80, 404);

        for (auto path : { "204"sv, "205"sv }) {
            auto previous_document = active_document(not_found).id();
            auto previous_owner = active_document(not_found).browser_owned_navigation();
            auto url = owned_navigation_url(path);
            not_found.navigate(url);
            pump_until([&] { return !not_found.is_loading(); }, std::chrono::seconds(20));
            VERIFY(active_document(not_found).id() == previous_document);
            VERIFY(active_document(not_found).creation_url() != url);
            VERIFY(active_document(not_found).browser_owned_navigation().ptr() == previous_owner.ptr());
        }

        auto redirect_url = owned_navigation_url("redirect"sv);
        auto& redirect = window.new_tab_from_url(redirect_url, Web::HTML::ActivateTab::Yes, BrowserWindow::TabLocation::end());
        auto final_url = owned_navigation_url("final"sv);
        pump_until([&] { return !redirect.is_loading() && redirect.view().url() == final_url && redirect.title() == qstring_from_ak_string(owned_navigation_expected_title("redirect-final"sv, 120)); }, std::chrono::seconds(20));
        VERIFY(!active_document(redirect).browser_owned_navigation());

        auto cross_redirect_url = owned_navigation_url("redirect-cross"sv);
        auto& cross_redirect = window.new_tab_from_url(cross_redirect_url, Web::HTML::ActivateTab::Yes, BrowserWindow::TabLocation::end());
        auto cross_final_url = owned_navigation_cross_site_url("final-cross"sv);
        pump_until([&] { return !cross_redirect.is_loading() && cross_redirect.view().url() == cross_final_url && cross_redirect.title() == qstring_from_ak_string(owned_navigation_expected_title("cross-final"sv, 120)); }, std::chrono::seconds(30));
        VERIFY(!active_document(cross_redirect).browser_owned_navigation());

        auto retry_url = owned_navigation_url("retry"sv);
        auto& retried = window.new_tab_from_url(retry_url, Web::HTML::ActivateTab::Yes, BrowserWindow::TabLocation::end());
        pump_until([&] { return !retried.is_loading() && retried.view().url() == retry_url && retried.title() == qstring_from_ak_string(owned_navigation_expected_title("retry"sv, 120)); }, std::chrono::seconds(30));
        VERIFY(!active_document(retried).browser_owned_navigation());

        auto& sandbox = run_owned_html("sandbox"sv, "sandbox"sv, 80);
        VERIFY(active_document(sandbox).origin().is_opaque());

        auto script_target = owned_navigation_url("script-target"sv);
        bootstrap_tab->view().run_javascript(MUST(String::formatted("location.href = '{}';", script_target.serialize())));
        pump_until([&] { return !bootstrap_tab->is_loading() && bootstrap_tab->view().url() == script_target && bootstrap_tab->title() == qstring_from_ak_string(owned_navigation_expected_title("script-target"sv, 50)); }, std::chrono::seconds(20));
        VERIFY(!active_document(*bootstrap_tab).browser_owned_navigation());

        auto& application = Application::the();
        auto& private_window = application.new_window({ URL::about_blank() }, application.configuration_for_new_window(), BrowserWindow::IsPopupWindow::No, WebView::IsPrivate::Yes, nullptr, {}, ShowWindow::No);
        ScopeGuard destroy_private_window = [&] {
            application.set_active_window(window);
            delete &private_window;
        };
        auto* private_tab = private_window.current_tab();
        VERIFY(private_tab);
        auto private_url = owned_navigation_url("private"sv);
        private_tab->navigate(private_url);
        auto private_title = qstring_from_ak_string(owned_navigation_expected_title("private"sv, 50));
        pump_until([&] { return !private_tab->is_loading() && private_tab->view().url() == private_url && private_tab->title() == private_title; }, std::chrono::seconds(20));
        VERIFY(!active_document(*private_tab).browser_owned_navigation());

        auto& file_downloader = WebView::Application::the().file_downloader();
        auto locate_download = [&](URL::URL const& url) -> Optional<WebView::FileDownloader::Download> {
            for (auto const& download : file_downloader.downloads()) {
                if (download.url == url && download.is_private == WebView::IsPrivate::No)
                    return download;
            }
            return {};
        };
        auto run_download = [&](StringView path, bool close_source_while_active) {
            auto url = owned_navigation_url(path);
            auto& download_tab = window.new_tab_from_url(url, Web::HTML::ActivateTab::Yes, BrowserWindow::TabLocation::end());
            RefPtr<WebView::BrowserOwnedNavigation> in_flight_owner;
            if (close_source_while_active) {
                pump_until([&] {
                    auto navigation = download_tab.view().traversable().uncommitted_navigation();
                    if (!navigation)
                        return false;
                    auto loader = navigation->loader();
                    if (!loader)
                        return false;
                    in_flight_owner = loader->browser_owned_navigation();
                    return !!in_flight_owner;
                }, std::chrono::seconds(10));
            }
            pump_until([&] {
                auto download = locate_download(url);
                if (!download.has_value())
                    return false;
                return WebView::FileDownloader::status_is_active(download->status)
                    || (!close_source_while_active && download->status == WebView::FileDownloader::DownloadStatus::Completed);
            }, std::chrono::seconds(20));
            auto current_download = locate_download(url);
            VERIFY(current_download.has_value());
            auto expected_name = path == "download-large"sv ? "owned-large.bin"sv : path == "download-short"sv ? "owned-short.bin"sv : "owned-gzip.bin"sv;
            VERIFY(current_download->destination.basename() == expected_name);
            if (close_source_while_active) {
                VERIFY(WebView::FileDownloader::status_is_active(current_download->status));
                VERIFY(in_flight_owner);
                VERIFY(in_flight_owner->has_owned_response());
                auto original_id = in_flight_owner->original_request_id();
                auto server = in_flight_owner->request_server();
                VERIFY(original_id.has_value() && server);
                VERIFY(window.definitely_close_tab(window.tab_index(&download_tab)));
                pump_until([&] {
                    auto metadata = server->ui_client().browser_navigation_metadata(original_id.value());
                    return !metadata.is_error() && !metadata.value().has_value();
                }, std::chrono::seconds(10));
            }
            pump_until([&] {
                auto download = locate_download(url);
                return download.has_value() && download->status == WebView::FileDownloader::DownloadStatus::Completed;
            }, std::chrono::seconds(30));
        };
        run_download("download-large"sv, true);
        run_download("download-short"sv, false);
        run_download("download-gzip"sv, false);

        (void)large;
        (void)slow;
    }

    static void verify_keyboard_context_menu_only(BrowserWindow& window)
    {
        auto* active_tab = window.current_tab();
        VERIFY(active_tab);
        auto active_id = active_tab->logical_tab_id();
        auto other_id = window.create_logical_tab_record(active_tab->url(), "Keyboard context dormant"_string, false, false);
        VERIFY(other_id.has_value());

        Vector<WebView::SessionTabId> leaves { WebView::SessionTabId { active_id }, WebView::SessionTabId { other_id.value() } };
        auto stack_result = window.create_stack_from_tabs(AK::move(leaves), "Keyboard context stack"_string);
        VERIFY(!stack_result.is_error());
        auto stack_id = stack_result.release_value();
        auto& model = window.session().tab_model();
        auto& registry = window.session().tab_host_registry();
        auto before_active = model.active_tab(window.m_logical_window_id);
        auto before_selected = model.selected_tab(window.m_logical_window_id);
        auto before_hosts = registry.host_count();
        auto before_lifecycle = model.lifecycle_counts();
        auto expected_urls = qstring_from_ak_string(model.tab(active_id)->url.serialize())
            + QLatin1Char('\n')
            + qstring_from_ak_string(model.tab(other_id.value())->url.serialize());

        auto& strip = window.m_tabs_container->tab_strip().primary_strip();
        strip.setFocus(Qt::OtherFocusReason);
        strip.set_selected(WebView::ModelItemId::stack(stack_id));
        auto* focused = QApplication::focusWidget();
        VERIFY(focused == &strip || focused == strip.viewport());

        bool action_triggered = false;
        QTimer::singleShot(0, &window, [&] {
            auto& menu = active_menu();
            auto* action = menu.findChild<QAction*>("CopyStackURLsAction");
            VERIFY(action && action->text() == QStringLiteral("Copy Stack URLs"));
            QObject::connect(action, &QAction::triggered, &menu, [&] { action_triggered = true; });
            click_action(menu, *action);
        });
        QKeyEvent context_key(QEvent::KeyPress, Qt::Key_F10, Qt::ShiftModifier);
        QApplication::sendEvent(focused, &context_key);

        VERIFY(context_key.isAccepted());
        VERIFY(action_triggered);
        VERIFY(QApplication::clipboard()->text() == expected_urls);
        VERIFY(model.active_tab(window.m_logical_window_id) == before_active);
        VERIFY(model.selected_tab(window.m_logical_window_id) == before_selected);
        VERIFY(registry.host_count() == before_hosts);
        auto after_lifecycle = model.lifecycle_counts();
        VERIFY(after_lifecycle.live_tab_count == before_lifecycle.live_tab_count);
        VERIFY(after_lifecycle.dormant_tab_count == before_lifecycle.dormant_tab_count);
    }

    static void verify_keyboard_reorder_only(BrowserWindow& window)
    {
        auto* active_tab = window.current_tab();
        VERIFY(active_tab);
        auto test_url = active_tab->url();
        auto first_id = window.create_logical_tab_record(test_url, "Keyboard reorder first"_string, false, false);
        auto second_id = window.create_logical_tab_record(test_url, "Keyboard reorder second"_string, false, false);
        VERIFY(first_id.has_value() && second_id.has_value());

        auto& model = window.session().tab_model();
        auto& registry = window.session().tab_host_registry();
        auto window_id = window.m_logical_window_id;
        auto before_order = model.children(window_id);
        VERIFY(before_order.size() >= 2);
        VERIFY(before_order[before_order.size() - 2] == WebView::ModelItemId::tab(first_id.value()));
        VERIFY(before_order[before_order.size() - 1] == WebView::ModelItemId::tab(second_id.value()));
        auto before_active = model.active_tab(window_id);
        auto before_selected = model.selected_tab(window_id);
        auto before_hosts = registry.host_count();
        auto before_lifecycle = model.lifecycle_counts();
        auto before_revision = model.revision();

        auto& strip = window.m_tabs_container->tab_strip().primary_strip();
        VERIFY(strip.projects(WebView::ModelItemId::tab(second_id.value())));
        strip.setFocus(Qt::OtherFocusReason);
        strip.set_selected(WebView::ModelItemId::tab(second_id.value()));
        auto* focused = QApplication::focusWidget();
        VERIFY(focused == &strip || focused == strip.viewport());

        QKeyEvent move_previous(QEvent::KeyPress, Qt::Key_PageUp, Qt::ControlModifier | Qt::ShiftModifier);
        QApplication::sendEvent(focused, &move_previous);
        VERIFY(move_previous.isAccepted());
        auto expected_order = before_order;
        expected_order[expected_order.size() - 2] = WebView::ModelItemId::tab(second_id.value());
        expected_order[expected_order.size() - 1] = WebView::ModelItemId::tab(first_id.value());
        VERIFY(model.children(window_id) == expected_order);
        VERIFY(model.revision() == before_revision + 1);
        VERIFY(model.active_tab(window_id) == before_active);
        VERIFY(model.selected_tab(window_id) == before_selected);
        VERIFY(registry.host_count() == before_hosts);
        auto after_lifecycle = model.lifecycle_counts();
        VERIFY(after_lifecycle.live_tab_count == before_lifecycle.live_tab_count);
        VERIFY(after_lifecycle.dormant_tab_count == before_lifecycle.dormant_tab_count);

        MUST(model.set_pinned(first_id.value(), true));
        // This fixture changes the model directly to set up a pinned boundary. Mirror the
        // BrowserWindow pin action's separate SessionStore write so restart restores it too.
        MUST(window.session().session_store->tab_pinned_changed(first_id.value(), true));
        auto pinned_boundary_order = model.children(window_id);
        auto pinned_boundary_revision = model.revision();
        strip.set_selected(WebView::ModelItemId::tab(second_id.value()));
        QKeyEvent cross_pinned(QEvent::KeyPress, Qt::Key_PageDown, Qt::ControlModifier | Qt::ShiftModifier);
        QApplication::sendEvent(focused, &cross_pinned);
        VERIFY(cross_pinned.isAccepted());
        VERIFY(model.children(window_id) == pinned_boundary_order);
        VERIFY(model.revision() == pinned_boundary_revision);
        VERIFY(model.active_tab(window_id) == before_active);
        VERIFY(model.selected_tab(window_id) == before_selected);
        VERIFY(registry.host_count() == before_hosts);
        after_lifecycle = model.lifecycle_counts();
        VERIFY(after_lifecycle.live_tab_count == before_lifecycle.live_tab_count);
        VERIFY(after_lifecycle.dormant_tab_count == before_lifecycle.dormant_tab_count);

        window.flush_tab_model_snapshot();
        auto snapshot = stored_snapshot(window);
        VERIFY(snapshot.has_value());
        VERIFY(snapshot->root_children == model.children(window_id));

        auto nested_first = window.create_logical_tab_record(test_url, "Nested keyboard first"_string, false, false);
        auto nested_second = window.create_logical_tab_record(test_url, "Nested keyboard second"_string, false, false);
        VERIFY(nested_first.has_value() && nested_second.has_value());
        Vector<WebView::SessionTabId> nested_leaves { WebView::SessionTabId { nested_first.value() }, WebView::SessionTabId { nested_second.value() } };
        auto outer_result = window.create_stack_from_tabs(AK::move(nested_leaves), "Keyboard reorder outer"_string);
        VERIFY(!outer_result.is_error());
        auto outer_stack = outer_result.release_value();
        auto nested_result = window.create_nested_stack(outer_stack, "Keyboard reorder nested"_string);
        VERIFY(!nested_result.is_error());
        auto nested_stack = nested_result.release_value();
        auto moved_into_nested = model.move_items({
            WebView::ModelItemId::tab(nested_first.value()),
            WebView::ModelItemId::tab(nested_second.value()),
        }, window_id, nested_stack, 0);
        VERIFY(!moved_into_nested.is_error());
        auto barrier_result = window.create_nested_stack(nested_stack, "Keyboard reorder barrier"_string);
        VERIFY(!barrier_result.is_error());
        auto barrier_stack = barrier_result.release_value();
        window.persist_stack_mutation();

        auto nested_order = model.children(window_id, nested_stack);
        VERIFY(nested_order == (Vector<WebView::ModelItemId> {
            WebView::ModelItemId::tab(nested_first.value()),
            WebView::ModelItemId::tab(nested_second.value()),
            WebView::ModelItemId::stack(barrier_stack),
        }));
        window.m_tabs_container->tab_strip().set_current_tab(nested_first.value());
        auto& nested_strip = window.m_tabs_container->tab_strip().secondary_strip();
        VERIFY(nested_strip.projects(WebView::ModelItemId::tab(nested_first.value())));
        VERIFY(nested_strip.projects(WebView::ModelItemId::tab(nested_second.value())));
        auto nested_before_active = model.active_tab(window_id);
        auto nested_before_selected = model.selected_tab(window_id);
        auto nested_before_current = window.m_tabs_container->current_tab_id();
        auto nested_before_hosts = registry.host_count();
        auto nested_before_lifecycle = model.lifecycle_counts();
        auto nested_before_revision = model.revision();

        nested_strip.setFocus(Qt::OtherFocusReason);
        nested_strip.set_selected(WebView::ModelItemId::tab(nested_second.value()));
        auto* nested_focused = QApplication::focusWidget();
        VERIFY(nested_focused == &nested_strip || nested_focused == nested_strip.viewport());
        QKeyEvent nested_move_previous(QEvent::KeyPress, Qt::Key_PageUp, Qt::ControlModifier | Qt::ShiftModifier);
        QApplication::sendEvent(nested_focused, &nested_move_previous);
        VERIFY(nested_move_previous.isAccepted());
        auto expected_nested_order = nested_order;
        expected_nested_order[0] = WebView::ModelItemId::tab(nested_second.value());
        expected_nested_order[1] = WebView::ModelItemId::tab(nested_first.value());
        VERIFY(model.children(window_id, nested_stack) == expected_nested_order);
        VERIFY(model.revision() == nested_before_revision + 1);
        VERIFY(model.active_tab(window_id) == nested_before_active);
        VERIFY(model.selected_tab(window_id) == nested_before_selected);
        VERIFY(window.m_tabs_container->current_tab_id() == nested_before_current);
        VERIFY(registry.host_count() == nested_before_hosts);
        auto nested_after_lifecycle = model.lifecycle_counts();
        VERIFY(nested_after_lifecycle.live_tab_count == nested_before_lifecycle.live_tab_count);
        VERIFY(nested_after_lifecycle.dormant_tab_count == nested_before_lifecycle.dormant_tab_count);

        auto revision_before_stack_boundary = model.revision();
        nested_strip.set_selected(WebView::ModelItemId::tab(nested_first.value()));
        QKeyEvent stack_header_boundary(QEvent::KeyPress, Qt::Key_PageDown, Qt::ControlModifier | Qt::ShiftModifier);
        QApplication::sendEvent(nested_focused, &stack_header_boundary);
        VERIFY(stack_header_boundary.isAccepted());
        VERIFY(model.children(window_id, nested_stack) == expected_nested_order);
        VERIFY(model.revision() == revision_before_stack_boundary);
        nested_strip.set_selected(WebView::ModelItemId::stack(barrier_stack));
        QKeyEvent focused_stack_header(QEvent::KeyPress, Qt::Key_PageUp, Qt::ControlModifier | Qt::ShiftModifier);
        QApplication::sendEvent(nested_focused, &focused_stack_header);
        VERIFY(focused_stack_header.isAccepted());
        VERIFY(model.revision() == revision_before_stack_boundary);
        VERIFY(model.active_tab(window_id) == nested_before_active);
        VERIFY(model.selected_tab(window_id) == nested_before_selected);
        VERIFY(registry.host_count() == nested_before_hosts);
        nested_after_lifecycle = model.lifecycle_counts();
        VERIFY(nested_after_lifecycle.live_tab_count == nested_before_lifecycle.live_tab_count);
        VERIFY(nested_after_lifecycle.dormant_tab_count == nested_before_lifecycle.dormant_tab_count);

        window.flush_tab_model_snapshot();
        auto nested_snapshot = stored_snapshot(window);
        VERIFY(nested_snapshot.has_value());
        auto stored_nested = nested_snapshot->stacks.find_if([&](auto const& entry) { return entry.stack.id == nested_stack; });
        VERIFY(stored_nested != nested_snapshot->stacks.end());
        VERIFY(stored_nested->children == expected_nested_order);
    }

    static void verify_copy_stack_urls_only(BrowserWindow& window)
    {
        auto* active_tab = window.current_tab();
        VERIFY(active_tab);
        auto& model = window.session().tab_model();
        auto& registry = window.session().tab_host_registry();
        auto window_id = window.m_logical_window_id;
        auto original_active = model.active_tab(window_id);
        auto original_selected = model.selected_tab(window_id);
        auto original_hosts = registry.host_count();
        auto original_lifecycle = model.lifecycle_counts();
        auto test_url = active_tab->url();

        Vector<WebView::SessionTabId> ids;
        for (auto title : { "Copy URLs A"sv, "Copy URLs B"sv, "Copy URLs C"sv }) {
            auto id = window.create_logical_tab_record(test_url, MUST(String::from_utf8(title)), false, false);
            VERIFY(id.has_value());
            ids.append(id.value());
        }
        Vector<WebView::SessionTabId> root_ids { ids[0], ids[1] };
        auto stack_result = window.create_stack_from_tabs(AK::move(root_ids), "Copy URLs root"_string);
        VERIFY(!stack_result.is_error());
        auto stack_id = stack_result.release_value();
        auto nested_result = window.create_nested_stack(stack_id, "Copy URLs nested"_string);
        VERIFY(!nested_result.is_error());
        auto nested_id = nested_result.release_value();
        auto moved = model.move_items({ WebView::ModelItemId::tab(ids[2]) }, window_id, nested_id, 0);
        VERIFY(!moved.is_error());

        auto lifecycle_after_setup = model.lifecycle_counts();
        VERIFY(registry.host_count() == original_hosts);
        VERIFY(model.active_tab(window_id) == original_active);
        VERIFY(model.selected_tab(window_id) == original_selected);
        VERIFY(lifecycle_after_setup.live_tab_count == original_lifecycle.live_tab_count);
        VERIFY(lifecycle_after_setup.dormant_tab_count == original_lifecycle.dormant_tab_count + ids.size());
        verify_copy_stack_urls(window, stack_id);
        VERIFY(registry.host_count() == original_hosts);
        VERIFY(model.active_tab(window_id) == original_active);
        VERIFY(model.selected_tab(window_id) == original_selected);
        VERIFY(model.lifecycle_counts().live_tab_count == lifecycle_after_setup.live_tab_count);
        VERIFY(model.lifecycle_counts().dormant_tab_count == lifecycle_after_setup.dormant_tab_count);
    }

    static QString selection_restart_marker_path()
    {
        return qEnvironmentVariable("LADYBIRD_TAB_SELECTION_RESTART_MARKER");
    }

    static QString root_stack_transfer_restart_marker_path()
    {
        return qEnvironmentVariable("LADYBIRD_TAB_ROOT_STACK_TRANSFER_RESTART_MARKER");
    }

    static QString root_stack_transfer_scale_marker_path()
    {
        return qEnvironmentVariable("LADYBIRD_TAB_ROOT_STACK_TRANSFER_SCALE_MARKER");
    }

    static bool collapse_stack_by_keyboard(BrowserWindow& window, WebView::StackId stack_id)
    {
        auto& model = window.session().tab_model();
        auto const* stack = model.stack(stack_id);
        VERIFY(stack && stack->window_id == window.m_logical_window_id);
        VERIFY(!stack->collapsed);

        auto active_before = model.active_tab(window.m_logical_window_id);
        auto selected_before = model.selected_tab(window.m_logical_window_id);
        auto current_before = window.m_tabs_container->current_tab_id();
        auto revision_before = model.revision();
        auto children = model.children(window.m_logical_window_id, stack_id);
        VERIFY(children.size() == 2);
        VERIFY(children[0].kind == WebView::ModelItemId::Kind::Tab);
        VERIFY(children[1].kind == WebView::ModelItemId::Kind::Tab);
        auto lifecycle_before = model.lifecycle_counts();
        auto& registry = window.session().tab_host_registry();
        auto host_count_before = registry.host_count();
        auto* active_host_before = active_before.has_value() ? registry.host(active_before.value()) : nullptr;

        // Clear any earlier coalesced topology write so this check proves the focused Space path itself schedules
        // persistence for the collapsed state.
        window.flush_tab_model_snapshot();
        VERIFY(!window.m_tab_model_snapshot_flush_pending);

        auto& strip = window.m_tabs_container->tab_strip();
        strip.set_mode(TabStackStrip::Mode::Horizontal);
        strip.set_stack_presentation(TabStackStrip::StackPresentation::Accordion);
        auto& primary = strip.primary_strip();
        auto stack_item = WebView::ModelItemId::stack(stack_id);
        VERIFY(primary.projects(stack_item));
        // Earlier menu searches can leave the virtualized root strip scrolled
        // away from this stack; bring its projected row back into view before
        // sending the focused keyboard event.
        primary.ensure_visible(stack_item);
        QApplication::processEvents();
        VERIFY(primary.item_rect_global(stack_item).has_value());
        primary.set_selected(stack_item);
        send_key_to_focused_strip(primary, Qt::Key_Space, Qt::NoModifier);
        QApplication::processEvents();

        stack = model.stack(stack_id);
        VERIFY(stack && stack->collapsed);
        VERIFY(model.revision() == revision_before + 1);
        VERIFY(window.m_tab_model_snapshot_flush_pending);
        VERIFY(!primary.item_rect_global(WebView::ModelItemId::tab(children[0].value)).has_value());
        VERIFY(model.active_tab(window.m_logical_window_id) == active_before);
        VERIFY(model.selected_tab(window.m_logical_window_id) == selected_before);
        VERIFY(window.m_tabs_container->current_tab_id() == current_before);
        VERIFY(registry.host_count() == host_count_before);
        if (active_before.has_value())
            VERIFY(registry.host(active_before.value()) == active_host_before);
        VERIFY(model.lifecycle_counts().live_tab_count == lifecycle_before.live_tab_count);
        VERIFY(model.lifecycle_counts().dormant_tab_count == lifecycle_before.dormant_tab_count);
        window.flush_tab_model_snapshot();
        VERIFY(!window.m_tab_model_snapshot_flush_pending);
        return stack->collapsed;
    }

    static void verify_window_scoped_bulk_collapse(BrowserWindow& window, WebView::StackId context_stack_id)
    {
        auto& model = window.session().tab_model();
        auto& registry = window.session().tab_host_registry();
        auto window_id = window.m_logical_window_id;
        auto active_before = model.active_tab(window_id);
        auto selected_before = model.selected_tab(window_id);
        auto current_before = window.m_tabs_container->current_tab_id();
        auto lifecycle_before = model.lifecycle_counts();
        auto hosts_before = registry.host_count();
        auto* active_host_before = active_before.has_value() ? registry.host(active_before.value()) : nullptr;

        auto trigger_bulk_action = [&](QString const& label) {
            bool triggered = false;
            QTimer::singleShot(0, &window, [&] {
                auto& menu = active_menu();
                auto* action = action_named(menu, label);
                VERIFY(action);
                QObject::connect(action, &QAction::triggered, &menu, [&] { triggered = true; });
                click_action(menu, *action);
            });
            window.show_model_item_context_menu(WebView::ModelItemId::stack(context_stack_id), window.mapToGlobal(QPoint { 80, 80 }));
            VERIFY(triggered);
        };

        // The keyboard step left the stack collapsed. Expand all, then collapse all again so the
        // persisted restart state remains collapsed while exercising both production menu actions.
        VERIFY(model.stack(context_stack_id)->collapsed);
        window.flush_tab_model_snapshot();
        auto revision_before_expand = model.revision();
        trigger_bulk_action("Expand All Stacks");
        VERIFY(model.revision() == revision_before_expand + 1);
        VERIFY(!model.stack(context_stack_id)->collapsed);
        VERIFY(window.m_tab_model_snapshot_flush_pending);
        window.flush_tab_model_snapshot();
        VERIFY(!window.m_tab_model_snapshot_flush_pending);

        auto revision_before_collapse = model.revision();
        trigger_bulk_action("Collapse All Stacks");
        VERIFY(model.revision() == revision_before_collapse + 1);
        VERIFY(model.stack(context_stack_id)->collapsed);
        VERIFY(window.m_tab_model_snapshot_flush_pending);
        window.flush_tab_model_snapshot();
        VERIFY(!window.m_tab_model_snapshot_flush_pending);

        // An idempotent request must not publish another revision or schedule a persistence write.
        auto revision_before_noop = model.revision();
        trigger_bulk_action("Collapse All Stacks");
        VERIFY(model.revision() == revision_before_noop);
        VERIFY(!window.m_tab_model_snapshot_flush_pending);

        VERIFY(model.active_tab(window_id) == active_before);
        VERIFY(model.selected_tab(window_id) == selected_before);
        VERIFY(window.m_tabs_container->current_tab_id() == current_before);
        VERIFY(registry.host_count() == hosts_before);
        if (active_before.has_value())
            VERIFY(registry.host(active_before.value()) == active_host_before);
        auto lifecycle_after = model.lifecycle_counts();
        VERIFY(lifecycle_after.live_tab_count == lifecycle_before.live_tab_count);
        VERIFY(lifecycle_after.dormant_tab_count == lifecycle_before.dormant_tab_count);
    }

    static void verify_bulk_collapse_window_scope_only(BrowserWindow& window)
    {
        auto& application = Application::the();
        auto& model = window.session().tab_model();
        auto& registry = window.session().tab_host_registry();
        auto source_window_id = window.m_logical_window_id;

        auto active_before_setup = model.active_tab(source_window_id);
        VERIFY(active_before_setup.has_value());
        Vector<WebView::SessionTabId> dormant_leaves;
        for (auto item : model.children(source_window_id)) {
            if (item.kind != WebView::ModelItemId::Kind::Tab)
                continue;
            auto const* record = model.tab(item.value);
            if (record && record->window_id == source_window_id && !record->pinned && record->id != active_before_setup.value())
                dormant_leaves.append(record->id);
        }
        VERIFY(dormant_leaves.size() == 2);
        auto created = window.create_stack_from_tabs(AK::move(dormant_leaves), "Bulk scope source"_string);
        VERIFY(!created.is_error());
        auto source_stack_id = created.release_value();
        auto nested_result = window.create_nested_stack(source_stack_id, "Bulk scope nested"_string);
        VERIFY(!nested_result.is_error());
        auto nested_stack_id = nested_result.release_value();

        Vector<URL::URL> foreign_initial_urls { URL::about_blank() };
        auto& foreign_window = application.new_window(foreign_initial_urls, application.configuration_for_new_window(), BrowserWindow::IsPopupWindow::No, WebView::IsPrivate::No, nullptr, {}, ShowWindow::Yes);
        VERIFY(&foreign_window.session() == &window.session());
        auto foreign_tab_id = foreign_window.current_tab()->logical_tab_id();
        auto foreign_stack_id = foreign_window.unused_stack_id();
        VERIFY(foreign_stack_id.has_value());
        MUST(model.create_stack({ .id = foreign_stack_id.value(), .window_id = foreign_window.m_logical_window_id, .name = "Bulk scope foreign"_string }));
        MUST(model.move_items({ WebView::ModelItemId::tab(foreign_tab_id) }, foreign_window.m_logical_window_id, foreign_stack_id.value(), 0, true));
        MUST(model.set_collapsed(foreign_stack_id.value(), true));

        VERIFY(model.stack(source_stack_id)->window_id == source_window_id);
        VERIFY(model.stack(nested_stack_id)->window_id == source_window_id);
        VERIFY(model.stack(foreign_stack_id.value())->window_id == foreign_window.m_logical_window_id);
        VERIFY(!model.stack(source_stack_id)->collapsed);
        VERIFY(!model.stack(nested_stack_id)->collapsed);
        VERIFY(model.stack(foreign_stack_id.value())->collapsed);

        application.set_active_window(window);
        auto source_active = model.active_tab(source_window_id);
        auto source_selected = model.selected_tab(source_window_id);
        auto foreign_active = model.active_tab(foreign_window.m_logical_window_id);
        auto foreign_selected = model.selected_tab(foreign_window.m_logical_window_id);
        auto source_current = window.m_tabs_container->current_tab_id();
        auto foreign_current = foreign_window.m_tabs_container->current_tab_id();
        auto source_active_host = source_active.has_value() ? registry.host(source_active.value()) : nullptr;
        auto foreign_active_host = foreign_active.has_value() ? registry.host(foreign_active.value()) : nullptr;
        auto host_count = registry.host_count();
        auto lifecycle = model.lifecycle_counts();

        auto invoke_from_source_context = [&](QString const& label) {
            bool triggered = false;
            QTimer::singleShot(0, &window, [&] {
                auto& menu = active_menu();
                auto* action = action_named(menu, label);
                VERIFY(action);
                QObject::connect(action, &QAction::triggered, &menu, [&] { triggered = true; });
                click_action(menu, *action);
            });
            window.show_model_item_context_menu(WebView::ModelItemId::stack(source_stack_id), window.mapToGlobal(QPoint { 80, 80 }));
            VERIFY(triggered);
        };

        window.flush_tab_model_snapshot();
        auto collapse_revision = model.revision();
        invoke_from_source_context("Collapse All Stacks");
        VERIFY(model.revision() == collapse_revision + 1);
        VERIFY(model.stack(source_stack_id)->collapsed);
        VERIFY(model.stack(nested_stack_id)->collapsed);
        VERIFY(model.stack(foreign_stack_id.value())->collapsed);
        window.flush_tab_model_snapshot();

        auto expand_revision = model.revision();
        invoke_from_source_context("Expand All Stacks");
        VERIFY(model.revision() == expand_revision + 1);
        VERIFY(!model.stack(source_stack_id)->collapsed);
        VERIFY(!model.stack(nested_stack_id)->collapsed);
        VERIFY(model.stack(foreign_stack_id.value())->collapsed);
        window.flush_tab_model_snapshot();

        VERIFY(model.active_tab(source_window_id) == source_active);
        VERIFY(model.selected_tab(source_window_id) == source_selected);
        VERIFY(model.active_tab(foreign_window.m_logical_window_id) == foreign_active);
        VERIFY(model.selected_tab(foreign_window.m_logical_window_id) == foreign_selected);
        VERIFY(window.m_tabs_container->current_tab_id() == source_current);
        VERIFY(foreign_window.m_tabs_container->current_tab_id() == foreign_current);
        VERIFY(registry.host_count() == host_count);
        if (source_active.has_value())
            VERIFY(registry.host(source_active.value()) == source_active_host);
        if (foreign_active.has_value())
            VERIFY(registry.host(foreign_active.value()) == foreign_active_host);
        auto lifecycle_after = model.lifecycle_counts();
        VERIFY(lifecycle_after.live_tab_count == lifecycle.live_tab_count);
        VERIFY(lifecycle_after.dormant_tab_count == lifecycle.dormant_tab_count);
    }

    static WebView::StackId create_keyboard_collapse_restart_stack(BrowserWindow& window)
    {
        auto& model = window.session().tab_model();
        VERIFY(window.tab_count() == 3);
        auto active_before = model.active_tab(window.m_logical_window_id);
        VERIFY(active_before.has_value());
        Vector<WebView::SessionTabId> dormant_siblings;
        for (auto item : model.children(window.m_logical_window_id)) {
            if (item.kind != WebView::ModelItemId::Kind::Tab)
                continue;
            auto const* record = model.tab(item.value);
            if (!record || record->window_id != window.m_logical_window_id || record->pinned || record->id == active_before.value())
                continue;
            dormant_siblings.append(record->id);
        }
        VERIFY(dormant_siblings.size() == 2);
        auto const lifecycle_before = model.lifecycle_counts();
        auto const hosts_before = window.session().tab_host_registry().host_count();
        auto created = window.create_stack_from_tabs(AK::move(dormant_siblings), "Selected Group"_string);
        VERIFY(!created.is_error());
        VERIFY(model.active_tab(window.m_logical_window_id) == active_before);
        VERIFY(window.session().tab_model().lifecycle_counts().live_tab_count == lifecycle_before.live_tab_count);
        VERIFY(window.session().tab_model().lifecycle_counts().dormant_tab_count == lifecycle_before.dormant_tab_count);
        VERIFY(window.session().tab_host_registry().host_count() == hosts_before);
        return created.release_value();
    }

    static void write_stack_selection_restart_expectation(BrowserWindow& window, WebView::StackId stack_id, bool expected_collapsed)
    {
        auto marker_path = selection_restart_marker_path();
        VERIFY(!marker_path.isEmpty());
        auto& model = window.session().tab_model();
        auto children = model.children(window.m_logical_window_id, stack_id);
        VERIFY(children.size() == 2);
        VERIFY(children[0].kind == WebView::ModelItemId::Kind::Tab);
        VERIFY(children[1].kind == WebView::ModelItemId::Kind::Tab);
        auto active_tab = model.active_tab(window.m_logical_window_id);
        auto selected_tab = model.selected_tab(window.m_logical_window_id);
        window.flush_tab_model_snapshot();

        std::ofstream marker(marker_path.toStdString(), std::ios::out | std::ios::trunc);
        VERIFY(marker.is_open());
        marker << stack_id.value << ' ' << children[0].value << ' ' << children[1].value << ' '
               << (active_tab.has_value() ? active_tab.value() : 0) << ' '
               << (selected_tab.has_value() ? selected_tab.value() : 0) << ' '
               << expected_collapsed << '\n';
        marker.flush();
        VERIFY(marker.good());
    }

    static void verify_stack_selection_after_restart(BrowserWindow& window)
    {
        auto marker_path = selection_restart_marker_path();
        VERIFY(!marker_path.isEmpty());
        std::ifstream marker(marker_path.toStdString());
        VERIFY(marker.is_open());
        i64 stack_id_value = 0;
        i64 first_tab_id = 0;
        i64 second_tab_id = 0;
        i64 expected_active_tab_id = 0;
        i64 expected_selected_tab_id = 0;
        bool expected_collapsed = false;
        marker >> stack_id_value >> first_tab_id >> second_tab_id >> expected_active_tab_id >> expected_selected_tab_id >> expected_collapsed;
        VERIFY(static_cast<bool>(marker));
        VERIFY(stack_id_value > 0 && first_tab_id > 0 && second_tab_id > 0);
        VERIFY(expected_active_tab_id >= 0 && expected_selected_tab_id >= 0);

        auto& model = window.session().tab_model();
        auto stack_id = WebView::StackId { stack_id_value };
        auto const* stack = model.stack(stack_id);
        VERIFY(stack);
        VERIFY(stack->window_id == window.m_logical_window_id);
        VERIFY(stack->name == "Selected Group"sv);
        VERIFY(stack->collapsed == expected_collapsed);
        VERIFY(model.children(window.m_logical_window_id, stack_id) == (Vector<WebView::ModelItemId> {
                   WebView::ModelItemId::tab(first_tab_id),
                   WebView::ModelItemId::tab(second_tab_id),
               }));
        for (auto tab_id : { first_tab_id, second_tab_id }) {
            auto const* tab = model.tab(tab_id);
            VERIFY(tab);
            VERIFY(tab->window_id == window.m_logical_window_id);
            VERIFY(tab->parent_stack == stack_id);
            VERIFY(!tab->pinned);
            VERIFY(tab->lifecycle == WebView::TabLifecycle::Dormant);
        }
        auto actual_active_tab = model.active_tab(window.m_logical_window_id);
        auto actual_selected_tab = model.selected_tab(window.m_logical_window_id);
        VERIFY((actual_active_tab.has_value() ? actual_active_tab.value() : 0) == expected_active_tab_id);
        VERIFY((actual_selected_tab.has_value() ? actual_selected_tab.value() : 0) == expected_selected_tab_id);

        auto& strip = window.m_tabs_container->tab_strip();
        strip.set_mode(TabStackStrip::Mode::Horizontal);
        strip.set_stack_presentation(TabStackStrip::StackPresentation::Accordion);
        QApplication::processEvents();
        auto& primary = strip.primary_strip();
        VERIFY(primary.item_rect_global(WebView::ModelItemId::stack(stack_id)).has_value());
        VERIFY(!primary.item_rect_global(WebView::ModelItemId::tab(first_tab_id)).has_value());
        VERIFY(!primary.item_rect_global(WebView::ModelItemId::tab(second_tab_id)).has_value());
    }

    static QString bookmark_import_restart_marker_path()
    {
        return qEnvironmentVariable("LADYBIRD_TAB_BOOKMARK_IMPORT_RESTART_MARKER");
    }

    static String bookmark_import_restart_signature(WebView::TabModel const& model, WebView::SessionWindowId window_id)
    {
        auto snapshot = MUST(WebView::TabModelSnapshot::capture(model, window_id));
        // Runtime-only title, generation, last-active timestamp, and live/loading state may change
        // when the restored active document starts. Compare persisted logical identity/topology.
        for (auto& row : snapshot.tabs) {
            row.record.title = {};
            row.record.lifecycle = WebView::TabLifecycle::Dormant;
            row.record.generation = 0;
            row.record.last_active = {};
        }
        return MUST(snapshot.encode());
    }

    static QString keyboard_reorder_restart_marker_path()
    {
        return qEnvironmentVariable("LADYBIRD_TAB_KEYBOARD_REORDER_RESTART_MARKER");
    }

    static void write_keyboard_reorder_restart_expectation(BrowserWindow& window)
    {
        auto marker_path = keyboard_reorder_restart_marker_path();
        VERIFY(!marker_path.isEmpty());
        auto& model = window.session().tab_model();
        auto expected = bookmark_import_restart_signature(model, window.m_logical_window_id);
        window.flush_tab_model_snapshot();
        auto bytes = expected.to_byte_string();
        std::ofstream marker(marker_path.toStdString(), std::ios::out | std::ios::binary | std::ios::trunc);
        VERIFY(marker.is_open());
        marker.write(bytes.characters(), static_cast<std::streamsize>(bytes.length()));
        marker.put('\n');
        marker.flush();
        VERIFY(marker.good());
    }

    static void log_keyboard_reorder_signature_difference(StringView expected_bytes, StringView actual_bytes)
    {
        auto expected = MUST(WebView::TabModelSnapshot::decode(expected_bytes));
        auto actual = MUST(WebView::TabModelSnapshot::decode(actual_bytes));
        warnln("[keyboard-reorder restart] top-level difference flags: version={}, window={}, root_order={}, active={}, selected={}, tab_count={}, stack_count={}",
            expected.version != actual.version,
            expected.window_id != actual.window_id,
            expected.root_children != actual.root_children,
            expected.active_tab != actual.active_tab,
            expected.selected_tab != actual.selected_tab,
            expected.tabs.size() != actual.tabs.size(),
            expected.stacks.size() != actual.stacks.size());

        size_t emitted = 0;
        for (auto const& expected_row : expected.tabs) {
            auto const& record = expected_row.record;
            auto actual_row = actual.tabs.find_if([&](auto const& row) { return row.record.id == record.id; });
            if (actual_row == actual.tabs.end()) {
                if (emitted++ < 8)
                    warnln("[keyboard-reorder restart] tab {} missing after restart", record.id);
                continue;
            }
            auto const& actual_record = actual_row->record;
            bool parent_differs = record.parent_stack != actual_record.parent_stack;
            bool pinned_differs = record.pinned != actual_record.pinned;
            bool keep_awake_differs = record.keep_awake != actual_record.keep_awake;
            bool url_differs = record.url.serialize() != actual_record.url.serialize();
            if ((parent_differs || pinned_differs || keep_awake_differs || url_differs) && emitted++ < 8) {
                warnln("[keyboard-reorder restart] tab {} differs: parent={}, pinned={}, keep_awake={}, url={}",
                    record.id, parent_differs, pinned_differs, keep_awake_differs, url_differs);
            }
        }
        emitted = 0;
        for (auto const& expected_row : expected.stacks) {
            auto const& stack = expected_row.stack;
            auto actual_row = actual.stacks.find_if([&](auto const& row) { return row.stack.id == stack.id; });
            if (actual_row == actual.stacks.end()) {
                if (emitted++ < 8)
                    warnln("[keyboard-reorder restart] stack {} missing after restart", stack.id.value);
                continue;
            }
            auto const& actual_stack = actual_row->stack;
            bool parent_differs = stack.parent_stack != actual_stack.parent_stack;
            bool order_differs = expected_row.children != actual_row->children;
            bool collapsed_differs = stack.collapsed != actual_stack.collapsed;
            bool keep_awake_differs = stack.keep_awake != actual_stack.keep_awake;
            bool last_active_differs = stack.last_active_tab != actual_stack.last_active_tab;
            bool name_differs = stack.name != actual_stack.name;
            bool color_differs = stack.color != actual_stack.color;
            if ((parent_differs || order_differs || collapsed_differs || keep_awake_differs || last_active_differs || name_differs || color_differs) && emitted++ < 8) {
                warnln("[keyboard-reorder restart] stack {} differs: parent={}, child_order={}, collapsed={}, keep_awake={}, last_active={}, name={}, color={}",
                    stack.id.value, parent_differs, order_differs, collapsed_differs, keep_awake_differs, last_active_differs, name_differs, color_differs);
            }
        }
    }

    static void verify_keyboard_reorder_after_restart(BrowserWindow& window)
    {
        auto marker_path = keyboard_reorder_restart_marker_path();
        VERIFY(!marker_path.isEmpty());
        std::ifstream marker(marker_path.toStdString(), std::ios::in | std::ios::binary);
        VERIFY(marker.is_open());
        std::string expected_bytes;
        VERIFY(static_cast<bool>(std::getline(marker, expected_bytes)));
        auto expected = MUST(String::from_utf8({ expected_bytes.data(), expected_bytes.size() }));

        auto& model = window.session().tab_model();
        auto& registry = window.session().tab_host_registry();
        auto actual = bookmark_import_restart_signature(model, window.m_logical_window_id);
        if (actual != expected)
            log_keyboard_reorder_signature_difference(expected.bytes_as_string_view(), actual.bytes_as_string_view());
        VERIFY(actual == expected);

        size_t restored_window_count = 0;
        BrowserWindow* restored_window = nullptr;
        for (auto* widget : QApplication::topLevelWidgets()) {
            auto* candidate = qobject_cast<BrowserWindow*>(widget);
            if (!candidate || &candidate->session() != &window.session())
                continue;
            ++restored_window_count;
            restored_window = candidate;
        }
        VERIFY(restored_window_count == 1);
        VERIFY(restored_window == &window);
        VERIFY(restored_window->m_logical_window_id == window.m_logical_window_id);

        auto active_id = model.active_tab(window.m_logical_window_id);
        VERIFY(active_id.has_value());
        VERIFY(registry.host_count() == 1);
        VERIFY(model.lifecycle_counts().live_tab_count == 1);
        VERIFY(registry.host(active_id.value()));
        auto actual_snapshot = MUST(WebView::TabModelSnapshot::capture(model, window.m_logical_window_id));
        for (auto const& row : actual_snapshot.tabs) {
            if (row.record.id == active_id.value()) {
                VERIFY(row.record.lifecycle == WebView::TabLifecycle::Live);
                VERIFY(registry.host(row.record.id));
            } else {
                VERIFY(row.record.lifecycle == WebView::TabLifecycle::Dormant);
                VERIFY(!registry.host(row.record.id));
            }
        }
    }

    static void write_bookmark_import_restart_expectation(BrowserWindow& window)
    {
        auto marker_path = bookmark_import_restart_marker_path();
        VERIFY(!marker_path.isEmpty());
        auto signature = bookmark_import_restart_signature(window.session().tab_model(), window.m_logical_window_id);
        auto bytes = signature.to_byte_string();
        std::ofstream marker(marker_path.toStdString(), std::ios::out | std::ios::binary | std::ios::trunc);
        VERIFY(marker.is_open());
        marker.write(bytes.characters(), static_cast<std::streamsize>(bytes.length()));
        marker.put('\n');
        marker.flush();
        VERIFY(marker.good());
        window.flush_tab_model_snapshot();
    }

    static void verify_bookmark_import_after_restart(BrowserWindow& window)
    {
        auto marker_path = bookmark_import_restart_marker_path();
        VERIFY(!marker_path.isEmpty());
        std::ifstream marker(marker_path.toStdString(), std::ios::in | std::ios::binary);
        VERIFY(marker.is_open());
        std::string expected_bytes;
        VERIFY(static_cast<bool>(std::getline(marker, expected_bytes)));
        auto expected = MUST(String::from_utf8({ expected_bytes.data(), expected_bytes.size() }));
        auto actual = bookmark_import_restart_signature(window.session().tab_model(), window.m_logical_window_id);
        VERIFY(actual == expected);

        if (qEnvironmentVariable("LADYBIRD_TAB_HARNESS_MODE") == QStringLiteral("bookmark-import-scale-verify")) {
            // Restore-session readiness means the host exists, not that its
            // foreground document has completed the no-store loopback request.
            // Wait for this exact active page and its response title before the
            // wrapper snapshots request arrivals and exits.
            auto* active_tab = window.current_tab();
            VERIFY(active_tab);
            auto import_prefix = ak_string_from_qstring(qEnvironmentVariable("LADYBIRD_TAB_IMPORT_URL_PREFIX"));
            VERIFY(!import_prefix.is_empty());
            auto expected_active_url_text = MUST(String::formatted("{}foreground/scale/0", import_prefix));
            auto expected_active_url = parse_url(expected_active_url_text.bytes_as_string_view());
            pump_until([&] {
                return active_tab->is_loaded()
                    && !active_tab->is_loading()
                    && active_tab->view().url() == expected_active_url
                    && active_tab->title() == QStringLiteral("restore fixture");
            }, std::chrono::seconds(30));
        }

        auto& model = window.session().tab_model();
        auto& registry = window.session().tab_host_registry();
        auto active_id = model.active_tab(window.m_logical_window_id);
        VERIFY(active_id.has_value());
        VERIFY(registry.host_count() == 1);
        VERIFY(model.lifecycle_counts().live_tab_count == 1);
        VERIFY(registry.host(active_id.value()));
        auto actual_snapshot = MUST(WebView::TabModelSnapshot::capture(model, window.m_logical_window_id));
        for (auto const& row : actual_snapshot.tabs) {
            if (row.record.id == active_id.value()) {
                VERIFY(row.record.lifecycle == WebView::TabLifecycle::Live);
                VERIFY(registry.host(row.record.id));
            } else {
                VERIFY(row.record.lifecycle == WebView::TabLifecycle::Dormant);
                VERIFY(!registry.host(row.record.id));
            }
        }
    }

    static Optional<WebView::StackId> first_stack(WebView::TabModel const& model, WebView::SessionWindowId window_id)
    {
        Vector<WebView::ModelItemId> pending;
        auto roots = model.children(window_id);
        for (auto it = roots.rbegin(); it != roots.rend(); ++it)
            pending.append(*it);
        while (!pending.is_empty()) {
            auto item = pending.take_last();
            if (item.kind != WebView::ModelItemId::Kind::Stack)
                continue;
            WebView::StackId id { item.value };
            if (auto const* stack = model.stack(id); stack && stack->window_id == window_id)
                return id;
            auto children = model.children(window_id, id);
            for (auto it = children.rbegin(); it != children.rend(); ++it)
                pending.append(*it);
        }
        return {};
    }

    static Optional<WebView::SessionTabId> first_leaf(WebView::TabModel const& model, WebView::StackId stack_id)
    {
        auto const* stack = model.stack(stack_id);
        if (!stack)
            return {};
        Vector<WebView::ModelItemId> pending;
        auto children = model.children(stack->window_id, stack_id);
        for (auto it = children.rbegin(); it != children.rend(); ++it)
            pending.append(*it);
        while (!pending.is_empty()) {
            auto item = pending.take_last();
            if (item.kind == WebView::ModelItemId::Kind::Tab)
                return WebView::SessionTabId { item.value };
            auto nested = model.children(stack->window_id, WebView::StackId { item.value });
            for (auto it = nested.rbegin(); it != nested.rend(); ++it)
                pending.append(*it);
        }
        return {};
    }

    static Optional<WebView::StackId> stack_named(WebView::TabModel const& model, WebView::SessionWindowId window_id, StringView name)
    {
        Vector<WebView::ModelItemId> pending;
        auto roots = model.children(window_id);
        for (auto it = roots.rbegin(); it != roots.rend(); ++it)
            pending.append(*it);
        while (!pending.is_empty()) {
            auto item = pending.take_last();
            if (item.kind == WebView::ModelItemId::Kind::Tab)
                continue;
            WebView::StackId id { item.value };
            auto const* stack = model.stack(id);
            VERIFY(stack);
            if (stack->window_id != window_id)
                continue;
            if (stack->name == name)
                return id;
            auto children = model.children(window_id, id);
            for (auto it = children.rbegin(); it != children.rend(); ++it)
                pending.append(*it);
        }
        return {};
    }

    static URL::URL parse_url(StringView input)
    {
        auto parsed = URL::Parser::basic_parse(input);
        VERIFY(parsed.has_value());
        return parsed.release_value();
    }

    static JsonObject bookmark_folder_json(StringView id, StringView title, JsonArray children)
    {
        JsonObject object;
        object.set("id"sv, id);
        object.set("type"sv, "folder"sv);
        object.set("title"sv, title);
        object.set("children"sv, move(children));
        return object;
    }

    static JsonObject bookmark_leaf_json(StringView id, URL::URL const& url, StringView title)
    {
        JsonObject object;
        object.set("id"sv, id);
        object.set("type"sv, "bookmark"sv);
        object.set("url"sv, url.serialize());
        object.set("title"sv, title);
        return object;
    }

    static Optional<QPoint> visible_position_of(TabStripView& view, WebView::ModelItemId id)
    {
        auto y = view.viewport()->height() / 2;
        for (int x = 0; x < view.viewport()->width(); ++x) {
            if (view.item_at({ x, y }) == id)
                return QPoint { x, y };
        }
        return {};
    }

    static Optional<Vector<WebView::ModelItemId>> visible_dormant_siblings(TabStripView& view, WebView::TabModel const& model)
    {
        Vector<WebView::ModelItemId> visible_tabs;
        auto y = view.viewport()->height() / 2;
        for (int x = 0; x < view.viewport()->width(); ++x) {
            auto item = view.item_at({ x, y });
            if (!item.has_value() || item->kind != WebView::ModelItemId::Kind::Tab)
                continue;
            if (!visible_tabs.is_empty() && visible_tabs.last() == item.value())
                continue;
            auto const* record = model.tab(item->value);
            if (record && record->lifecycle == WebView::TabLifecycle::Dormant && !record->pinned)
                visible_tabs.append(item.value());
        }
        if (visible_tabs.size() < 2)
            return {};
        return visible_tabs;
    }

    static void verify_dormant_drag_reorder(BrowserWindow& window)
    {
        auto& model = window.session().tab_model();
        auto& registry = window.session().tab_host_registry();
        auto& tabs = window.m_tabs_container->tab_strip();
        auto& primary = tabs.primary_strip();
        auto& secondary = tabs.secondary_strip();

        struct ScrollSource {
            Optional<WebView::StackId> parent_stack;
            WebView::SessionTabId tab_id;
        };
        Optional<ScrollSource> scroll_source;
        Vector<Optional<WebView::StackId>> parents;
        parents.append({});
        for (size_t parent_index = 0; parent_index < parents.size() && !scroll_source.has_value(); ++parent_index) {
            auto parent_stack = parents[parent_index];
            size_t eligible_dormant_tabs = 0;
            Optional<WebView::SessionTabId> first_eligible_tab;
            for (auto child : model.children(window.m_logical_window_id, parent_stack)) {
                if (child.kind == WebView::ModelItemId::Kind::Stack) {
                    auto const* stack = model.stack({ child.value });
                    if (stack && stack->window_id == window.m_logical_window_id && !stack->collapsed)
                        parents.append(stack->id);
                    continue;
                }
                if (child.kind != WebView::ModelItemId::Kind::Tab)
                    continue;
                auto const* record = model.tab(child.value);
                if (!record || record->window_id != window.m_logical_window_id || record->pinned || record->lifecycle != WebView::TabLifecycle::Dormant)
                    continue;
                if (!first_eligible_tab.has_value())
                    first_eligible_tab = record->id;
                ++eligible_dormant_tabs;
            }
            // Select a row with enough same-parent dormant leaves to guarantee real scrollbar travel.
            if (eligible_dormant_tabs >= 20 && first_eligible_tab.has_value())
                scroll_source = ScrollSource { parent_stack, first_eligible_tab.value() };
        }
        VERIFY(scroll_source.has_value());
        tabs.set_current_tab(scroll_source->tab_id);
        QApplication::processEvents();
        auto* row = scroll_source->parent_stack.has_value() ? &secondary : &primary;
        row->horizontalScrollBar()->setValue(row->horizontalScrollBar()->minimum());
        auto pair = visible_dormant_siblings(*row, model);
        VERIFY(pair.has_value());
        auto source = pair.value()[0];
        auto source_position = visible_position_of(*row, source);
        VERIFY(source_position.has_value());

        auto source_record = model.tab(source.value);
        VERIFY(source_record);
        VERIFY(source_record->lifecycle == WebView::TabLifecycle::Dormant);
        VERIFY(!source_record->pinned);
        auto source_parent = source_record->parent_stack;
        auto old_active = model.active_tab(window.m_logical_window_id);
        auto old_host_count = registry.host_count();
        auto old_live_count = model.lifecycle_counts().live_tab_count;
        auto old_siblings = model.children(window.m_logical_window_id, source_parent);
        auto source_index = old_siblings.find_first_index(source);
        VERIFY(source_index.has_value());

        auto* scrollbar = row->horizontalScrollBar();
        auto old_scroll_value = scrollbar->value();
        auto destination_local = QPoint { row->viewport()->width() - 2, row->viewport()->height() / 2 };
        auto source_global = row->viewport()->mapToGlobal(source_position.value());
        log_harness_stage("dormant drag: sending press");
        QMouseEvent press(QEvent::MouseButtonPress, QPointF(source_position.value()), QPointF(source_position.value()), QPointF(source_global), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(row->viewport(), &press);
        // Focusing the browser window can complete a pending layout and move the strip. Let
        // that settle, then move the pointer to the edge in the strip's current global geometry.
        QApplication::processEvents();
        destination_local = QPoint { row->viewport()->width() - 2, row->viewport()->height() / 2 };
        auto destination_global = row->viewport()->mapToGlobal(destination_local);
        auto initial_target = row->item_at(destination_local);
        log_harness_stage("dormant drag: moving to edge for auto-scroll");
        QMouseEvent move(QEvent::MouseMove, QPointF(destination_local), QPointF(destination_local), QPointF(destination_global), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(row->viewport(), &move);
        QEventLoop auto_scroll_wait;
        QTimer::singleShot(150, &auto_scroll_wait, &QEventLoop::quit);
        auto_scroll_wait.exec();
        VERIFY(scrollbar->value() > old_scroll_value);
        auto target = row->item_at(destination_local);
        VERIFY(target.has_value() && target.value() != source);
        if (initial_target.has_value())
            VERIFY(target != initial_target);
        VERIFY(target->kind == WebView::ModelItemId::Kind::Tab);
        auto target_record = model.tab(target->value);
        VERIFY(target_record && target_record->window_id == window.m_logical_window_id && target_record->parent_stack == source_parent);
        VERIFY(target_record->lifecycle == WebView::TabLifecycle::Dormant && !target_record->pinned);
        auto target_index = old_siblings.find_first_index(target.value());
        VERIFY(target_index.has_value());
        auto target_rect = row->item_rect_global(target.value());
        VERIFY(target_rect.has_value());
        // The viewport edge can intersect a partially visible item on either side of its
        // center, so derive the expected sibling slot from the actual pointer/target geometry.
        bool drop_after_target = destination_global.x() >= target_rect->center().x();
        log_harness_stage("dormant drag: sending release");
        QMouseEvent release(QEvent::MouseButtonRelease, QPointF(destination_local), QPointF(destination_local), QPointF(destination_global), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(row->viewport(), &release);
        log_harness_stage("dormant drag: release returned");

        auto new_siblings = model.children(window.m_logical_window_id, source_parent);
        auto expected_destination = target_index.value() + (drop_after_target ? 1 : 0);
        if (source_index.value() < expected_destination)
            --expected_destination;
        VERIFY(expected_destination < new_siblings.size());
        VERIFY(new_siblings[expected_destination] == source);
        VERIFY(model.tab(source.value)->lifecycle == WebView::TabLifecycle::Dormant);
        VERIFY(model.tab(target->value)->lifecycle == WebView::TabLifecycle::Dormant);
        VERIFY(model.active_tab(window.m_logical_window_id) == old_active);
        VERIFY(registry.host_count() == old_host_count);
        VERIFY(model.lifecycle_counts().live_tab_count == old_live_count);
        outln("PASS: dragging a dormant tab reordered siblings without activation or host creation.");
    }

    static void verify_dormant_pointer_dwell_grouping(BrowserWindow& window, WebView::StackId parent_stack)
    {
        auto& model = window.session().tab_model();
        auto& registry = window.session().tab_host_registry();
        auto& tabs = window.m_tabs_container->tab_strip();
        auto children = model.children(window.m_logical_window_id, parent_stack);
        VERIFY(children.size() == 2u);
        VERIFY(children[0].kind == WebView::ModelItemId::Kind::Tab);
        VERIFY(children[1].kind == WebView::ModelItemId::Kind::Tab);
        auto original_children = children;
        // Drag the second leaf onto the first so ungrouping the test-created stack restores the
        // exact original order used by the independent restart-persistence assertion.
        auto source = children[1];
        auto target = children[0];
        auto const* source_record = model.tab(source.value);
        auto const* target_record = model.tab(target.value);
        VERIFY(source_record && target_record);
        VERIFY(source_record->lifecycle == WebView::TabLifecycle::Dormant && !source_record->pinned);
        VERIFY(target_record->lifecycle == WebView::TabLifecycle::Dormant && !target_record->pinned);

        window.m_tabs_container->set_mode(TabStackStrip::Mode::Horizontal);
        tabs.set_current_tab(source_record->id);
        QApplication::processEvents();
        auto& view = tabs.secondary_strip();
        auto source_position = visible_position_of(view, source);
        auto target_position = visible_position_of(view, target);
        VERIFY(source_position.has_value() && target_position.has_value());

        auto active_before = model.active_tab(window.m_logical_window_id);
        VERIFY(active_before.has_value());
        auto* active_host_before = registry.host(active_before.value());
        VERIFY(active_host_before);
        auto current_before = window.m_tabs_container->current_tab_id();
        auto hosts_before = registry.host_count();
        auto counts_before = model.lifecycle_counts();
        auto stack_count_before = model.stack_count();
        auto revision_before = model.revision();
        auto source_global = view.viewport()->mapToGlobal(source_position.value());
        auto target_global = view.viewport()->mapToGlobal(target_position.value());

        QMouseEvent press(QEvent::MouseButtonPress, QPointF(source_position.value()), QPointF(source_position.value()), QPointF(source_global), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(view.viewport(), &press);
        QMouseEvent move(QEvent::MouseMove, QPointF(target_position.value()), QPointF(target_position.value()), QPointF(target_global), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(view.viewport(), &move);

        // Keep the pointer stationary and let the real strip-owned timer promote the feedback.
        QEventLoop dwell_wait;
        QTimer::singleShot(520, &dwell_wait, &QEventLoop::quit);
        dwell_wait.exec();
        VERIFY(view.drag_feedback_item() == Optional<WebView::ModelItemId> { target });
        VERIFY(view.drag_feedback() == Optional<TabStripView::DragFeedback> { TabStripView::DragFeedback::Group });

        QMouseEvent release(QEvent::MouseButtonRelease, QPointF(target_position.value()), QPointF(target_position.value()), QPointF(target_global), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(view.viewport(), &release);

        VERIFY(model.revision() == revision_before + 1);
        VERIFY(model.stack_count() == stack_count_before + 1);
        auto const* updated_source = model.tab(source.value);
        auto const* updated_target = model.tab(target.value);
        VERIFY(updated_source && updated_target);
        VERIFY(updated_source->parent_stack.has_value() && updated_source->parent_stack == updated_target->parent_stack);
        VERIFY(updated_source->parent_stack.value() != parent_stack);
        VERIFY(model.children(window.m_logical_window_id, updated_source->parent_stack.value()) == (Vector<WebView::ModelItemId> { target, source }));
        VERIFY(model.active_tab(window.m_logical_window_id) == active_before);
        VERIFY(window.m_tabs_container->current_tab_id() == current_before);
        VERIFY(registry.host_count() == hosts_before);
        VERIFY(registry.host(active_before.value()) == active_host_before);
        auto counts_after = model.lifecycle_counts();
        VERIFY(counts_after.live_tab_count == counts_before.live_tab_count);
        VERIFY(counts_after.dormant_tab_count == counts_before.dormant_tab_count);

        auto temporary_stack = updated_source->parent_stack.value();
        MUST(model.ungroup_stack(temporary_stack));
        VERIFY(model.children(window.m_logical_window_id, parent_stack) == original_children);
        VERIFY(model.stack_count() == stack_count_before);
        window.flush_tab_model_snapshot();
    }

    // Regression: dragging a multi-selection moves the whole group as one unit —
    // one model revision per drop, relative order preserved, drop-onto-tab yields
    // one new stack with children [target, ...dragged].
    //
    // NOTE: this file is wired to no CMake target in this checkout
    // (BrowserWindowTabsTest.cmake builds only TestBrowserWindowGestures,
    // TestCopyPageURLContextMenu and the other named harnesses), and its
    // #include <LibWebView/BookmarkStore.h> is dead at HEAD (the class lives at
    // UI/Qt/BookmarkStore.h). This case therefore compiles and runs nowhere
    // today. That is a pre-existing gap and is not fixed here.
    static void verify_multi_selection_group_drop(BrowserWindow& window)
    {
        auto& model = window.session().tab_model();
        auto& registry = window.session().tab_host_registry();
        auto& strip = window.m_tabs_container->tab_strip();
        auto window_id = window.m_logical_window_id;

        // Borrow four contiguous dormant unpinned siblings from any row so the
        // case does not disturb the 3,000-tab fixture's tab count.
        Vector<Optional<WebView::StackId>> candidate_parents;
        candidate_parents.append({});
        Optional<WebView::StackId> source_parent;
        Vector<WebView::ModelItemId> fixture;
        for (size_t parent_index = 0; parent_index < candidate_parents.size() && !source_parent.has_value(); ++parent_index) {
            auto parent = candidate_parents[parent_index];
            auto children = model.children(window_id, parent);
            for (auto child : children) {
                if (child.kind != WebView::ModelItemId::Kind::Stack)
                    continue;
                auto const* stack = model.stack({ child.value });
                if (stack && stack->window_id == window_id && !stack->collapsed)
                    candidate_parents.append(stack->id);
            }
            for (size_t start = 0; start + 3 < children.size() && !source_parent.has_value(); ++start) {
                bool eligible = true;
                for (size_t offset = 0; offset < 4; ++offset) {
                    auto item = children[start + offset];
                    auto const* record = item.kind == WebView::ModelItemId::Kind::Tab ? model.tab(item.value) : nullptr;
                    if (!record || record->window_id != window_id || record->pinned || record->lifecycle != WebView::TabLifecycle::Dormant) {
                        eligible = false;
                        break;
                    }
                }
                if (!eligible)
                    continue;
                source_parent = parent;
                for (size_t offset = 0; offset < 4; ++offset)
                    fixture.append(children[start + offset]);
            }
        }
        VERIFY(source_parent.has_value() && fixture.size() == 4u);
        auto original_children = model.children(window_id, source_parent);
        auto target_item = fixture[0];
        Vector<WebView::ModelItemId> dragged_items { fixture[1], fixture[2], fixture[3] };
        auto target_id = model.tab(target_item.value)->id;
        Vector<WebView::SessionTabId> dragged_ids;
        for (auto item : dragged_items)
            dragged_ids.append(model.tab(item.value)->id);

        auto hosts_before = registry.host_count();
        auto counts_before = model.lifecycle_counts();
        auto active_before = model.active_tab(window_id);

        // A scratch stack gives the group one source row and a distinct landing
        // row (the stack's parent), so the drop is a real cross-row move.
        Vector<WebView::SessionTabId> stack_tabs { target_id, dragged_ids[0], dragged_ids[1], dragged_ids[2] };
        auto stack_result = window.create_stack_from_tabs(AK::move(stack_tabs), "Harness group drop"_string);
        VERIFY(!stack_result.is_error());
        auto source_stack = stack_result.release_value();
        VERIFY(model.stack(source_stack)->parent_stack == source_parent);
        VERIFY(model.children(window_id, source_stack) == (Vector<WebView::ModelItemId> { target_item, dragged_items[0], dragged_items[1], dragged_items[2] }));

        strip.set_current_tab(dragged_ids[0]);
        QApplication::processEvents();
        auto& view = strip.secondary_strip();
        VERIFY(view.projects(dragged_items[0]));

        // Case 1: a three-tab multi-selection dropped beside the scratch stack
        // lands in the parent row as one move_items, keeping the group's order.
        strip.clear_multi_selection();
        for (auto id : dragged_ids)
            click_tab_with_modifiers(view, id, Qt::ControlModifier);
        VERIFY(strip.selected_tab_ids() == dragged_ids);
        auto move_revision_before = model.revision();
        auto move_stacks_before = model.stack_count();
        TabStackDragIntent::DropIntent move_out {
            .kind = TabStackDragIntent::DropKind::Reorder,
            .source = dragged_items[0],
            .target = WebView::ModelItemId::stack(source_stack),
            .source_window = window_id,
            .target_window = window_id,
            .side = TabStackDragIntent::Side::After,
        };
        window.handle_tab_stack_drop_intent(move_out);
        VERIFY(model.revision() == move_revision_before + 1);
        VERIFY(model.stack_count() == move_stacks_before);
        auto parent_children = model.children(window_id, source_parent);
        auto stack_position = parent_children.find_first_index(WebView::ModelItemId::stack(source_stack));
        VERIFY(stack_position.has_value() && stack_position.value() + 3 < parent_children.size());
        VERIFY(parent_children[stack_position.value() + 1] == dragged_items[0]);
        VERIFY(parent_children[stack_position.value() + 2] == dragged_items[1]);
        VERIFY(parent_children[stack_position.value() + 3] == dragged_items[2]);
        VERIFY(model.children(window_id, source_stack) == (Vector<WebView::ModelItemId> { target_item }));

        MUST(model.move_items({ dragged_items[0], dragged_items[1], dragged_items[2] }, window_id, source_stack, 1));
        VERIFY(model.children(window_id, source_stack) == (Vector<WebView::ModelItemId> { target_item, dragged_items[0], dragged_items[1], dragged_items[2] }));

        // Case 2: the same multi-selection dropped onto a fourth tab creates one
        // stack whose children are exactly [target, d1, d2, d3].
        strip.clear_multi_selection();
        for (auto id : dragged_ids)
            click_tab_with_modifiers(view, id, Qt::ControlModifier);
        VERIFY(strip.selected_tab_ids() == dragged_ids);
        auto group_revision_before = model.revision();
        auto group_stacks_before = model.stack_count();
        TabStackDragIntent::DropIntent group {
            .kind = TabStackDragIntent::DropKind::Group,
            .source = dragged_items[0],
            .target = target_item,
            .source_window = window_id,
            .target_window = window_id,
            .side = TabStackDragIntent::Side::After,
        };
        window.handle_tab_stack_drop_intent(group);
        VERIFY(model.revision() == group_revision_before + 1);
        VERIFY(model.stack_count() == group_stacks_before + 1);
        // The active tab is neither the target nor a group member, so no name editor.
        VERIFY(window.m_stack_name_editor.isNull());
        auto const* target_record = model.tab(target_item.value);
        VERIFY(target_record && target_record->parent_stack.has_value());
        auto grouped_stack = target_record->parent_stack.value();
        VERIFY(grouped_stack != source_stack);
        VERIFY(model.stack(grouped_stack)->parent_stack == Optional<WebView::StackId> { source_stack });
        VERIFY(model.children(window_id, grouped_stack) == (Vector<WebView::ModelItemId> { target_item, dragged_items[0], dragged_items[1], dragged_items[2] }));

        MUST(model.ungroup_stack(grouped_stack));
        VERIFY(model.children(window_id, source_stack) == (Vector<WebView::ModelItemId> { target_item, dragged_items[0], dragged_items[1], dragged_items[2] }));
        MUST(model.ungroup_stack(source_stack));
        VERIFY(model.children(window_id, source_parent) == original_children);
        VERIFY(model.active_tab(window_id) == active_before);
        VERIFY(registry.host_count() == hosts_before);
        auto counts_after = model.lifecycle_counts();
        VERIFY(counts_after.live_tab_count == counts_before.live_tab_count);
        VERIFY(counts_after.dormant_tab_count == counts_before.dormant_tab_count);
        strip.clear_multi_selection();
        window.flush_tab_model_snapshot();
        outln("PASS: a three-tab multi-selection moved as one ordered group to another row (one revision) and dropped onto a tab created a single [target, ...dragged] stack.");
    }

    static QAction* find_folder_menu_action(QMenu& menu, QString const& folder_id, QString const& label, QMenu*& containing_menu)
    {
        for (auto* action : menu.actions()) {
            if (action->text() == label && action->property("target_folder_id").toString() == folder_id) {
                containing_menu = &menu;
                return action;
            }
            if (auto* submenu = action->menu()) {
                if (auto* nested = find_folder_menu_action(*submenu, folder_id, label, containing_menu))
                    return nested;
            }
        }
        return nullptr;
    }

    static QMenu* find_folder_submenu(QMenu& menu, QString const& folder_id)
    {
        if (menu.property("id").toString() == folder_id)
            return &menu;
        for (auto* action : menu.actions()) {
            if (auto* submenu = action->menu()) {
                if (auto* nested = find_folder_submenu(*submenu, folder_id))
                    return nested;
            }
        }
        return nullptr;
    }

    static bool find_bookmark_folder_path(Vector<String>& path, Vector<WebView::BookmarkItem> const& items, StringView folder_id)
    {
        for (auto const& item : items) {
            if (!item.is_folder())
                continue;

            path.append(item.id);
            if (item.id == folder_id || find_bookmark_folder_path(path, item.folder().children, folder_id))
                return true;
            path.take_last();
        }
        return false;
    }

    static QMenu* bookmark_toolbar_menu_for_id(BrowserWindow& window, StringView folder_id)
    {
        auto id = qstring_from_ak_string(folder_id);
        auto* tab = window.current_tab();
        if (!tab)
            return nullptr;
        for (auto* action : tab->bookmarks_bar().actions()) {
            if (action->property("id").toString() == id)
                return action->menu();
        }
        return nullptr;
    }

    static void verify_lazy_bookmark_menu_population(BrowserWindow& window, StringView imported_root_id, StringView nested_folder_id, StringView nested_child_id, StringView leaf_id)
    {
        auto& model = window.session().tab_model();
        auto& registry = window.session().tab_host_registry();
        auto revision_before = model.revision();
        auto active_before = model.active_tab(window.m_logical_window_id);
        auto hosts_before = registry.host_count();

        auto* imported_root = bookmark_toolbar_menu_for_id(window, imported_root_id);
        VERIFY(imported_root);
        VERIFY(imported_root->actions().isEmpty());

        auto popup_at = [&](QMenu& menu) {
            menu.popup(window.mapToGlobal(QPoint { 80, 80 }));
            QApplication::processEvents();
        };
        popup_at(*imported_root);
        auto* nested_folder = find_folder_submenu(*imported_root, qstring_from_ak_string(nested_folder_id));
        VERIFY(nested_folder);
        VERIFY(nested_folder->actions().isEmpty());

        popup_at(*nested_folder);
        auto* nested_child = find_folder_submenu(*nested_folder, qstring_from_ak_string(nested_child_id));
        VERIFY(nested_child);
        VERIFY(nested_child->actions().isEmpty());

        popup_at(*nested_child);
        auto leaf_native_action = [&]() -> QAction* {
            for (auto* action : nested_child->actions()) {
                if (action->property("id").toString() == qstring_from_ak_string(leaf_id))
                    return action;
            }
            return nullptr;
        };
        auto* leaf_action = leaf_native_action();
        VERIFY(leaf_action);
        auto stable_action_count = nested_child->actions().size();
        nested_child->close();
        QApplication::processEvents();
        popup_at(*nested_child);
        VERIFY(nested_child->actions().size() == stable_action_count);
        VERIFY(leaf_native_action() == leaf_action);

        nested_child->close();
        nested_folder->close();
        imported_root->close();
        QApplication::processEvents();

        auto callback_count = 0;
        auto source_menu = Optional<NonnullRefPtr<WebView::Menu>> { WebView::Menu::create("Lazy observer lifetime test"sv) };
        auto source_action = WebView::Action::create("Guarded source action"sv, WebView::ActionID::BookmarkItem, [&] { ++callback_count; });
        source_menu.value()->add_action(source_action);
        auto nested_source_menu = WebView::Menu::create("Nested lazy source menu"sv);
        nested_source_menu->add_action(WebView::Action::create("Nested source action"sv, WebView::ActionID::BookmarkItem, [] { }));
        source_menu.value()->add_submenu(nested_source_menu);
        QPointer<QMenu> observed_native_menu = create_lazy_bookmark_menu(window, *source_menu.value());
        popup_at(*observed_native_menu);
        VERIFY(observed_native_menu->actions().size() == 2);
        QAction* guarded_native_action = nullptr;
        QPointer<QMenu> retired_nested_menu;
        for (auto* action : observed_native_menu->actions()) {
            if (action->menu())
                retired_nested_menu = action->menu();
            else
                guarded_native_action = action;
        }
        VERIFY(guarded_native_action && retired_nested_menu);
        source_menu.value()->set_visible(false);
        VERIFY(!observed_native_menu->menuAction()->isVisible());
        source_menu.value()->set_visible(true);
        source_menu.clear();
        guarded_native_action->trigger();
        VERIFY(callback_count == 0);
        observed_native_menu->close();
        QApplication::processEvents();
        popup_at(*observed_native_menu);
        VERIFY(observed_native_menu->actions().isEmpty());
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        VERIFY(!retired_nested_menu);
        observed_native_menu->close();
        observed_native_menu->deleteLater();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        VERIFY(!observed_native_menu);
        source_action->set_text("Action survives its native menu"sv);

        QWidget temporary_action_parent(&window);
        auto retry_source_menu = WebView::Menu::create("Lazy owner retry test"sv);
        retry_source_menu->add_action(WebView::Action::create("Retry source action"sv, WebView::ActionID::BookmarkItem, [] { }));
        QPointer<QMenu> retry_native_menu = create_lazy_bookmark_menu(temporary_action_parent, *retry_source_menu);
        temporary_action_parent.setParent(nullptr);
        popup_at(*retry_native_menu);
        VERIFY(retry_native_menu->actions().isEmpty());
        retry_native_menu->close();
        temporary_action_parent.setParent(&window);
        popup_at(*retry_native_menu);
        VERIFY(retry_native_menu->actions().size() == 1);
        retry_native_menu->close();
        retry_native_menu->deleteLater();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

        VERIFY(model.revision() == revision_before);
        VERIFY(model.active_tab(window.m_logical_window_id) == active_before);
        VERIFY(registry.host_count() == hosts_before);
    }

    static bool activate_bookmark_folder_action(BrowserWindow& origin, StringView folder_id, WebView::BookmarkFolderStackOpenMode mode, BrowserWindow* make_active_after_menu_open = nullptr)
    {
        auto* current_tab = origin.current_tab();
        if (!current_tab)
            return false;
        auto target_id = qstring_from_ak_string(folder_id);
        auto folder_path = Vector<String> {};
        if (!find_bookmark_folder_path(folder_path, WebView::Application::bookmark_store().root_items(), folder_id) || folder_path.is_empty())
            return false;

        QMenu* folder_menu = nullptr;
        for (auto* action : current_tab->bookmarks_bar().actions()) {
            if (action->property("id").toString() == qstring_from_ak_string(folder_path[0])) {
                folder_menu = action->menu();
                break;
            }
        }
        if (!folder_menu)
            return false;

        // Every level now starts as an empty native shell. Open each ancestor
        // in turn so the real aboutToShow route creates the next folder shell.
        for (size_t depth = 1; depth < folder_path.size(); ++depth) {
            folder_menu->popup(origin.mapToGlobal(QPoint { 80, 80 }));
            QApplication::processEvents();
            auto* child_menu = find_folder_submenu(*folder_menu, qstring_from_ak_string(folder_path[depth]));
            folder_menu->close();
            QApplication::processEvents();
            if (!child_menu)
                return false;
            folder_menu = child_menu;
        }

        auto label = mode == WebView::BookmarkFolderStackOpenMode::Foreground
            ? QStringLiteral("Open Folder as Stack in Foreground")
            : QStringLiteral("Open Folder as Stack in Background");
        log_harness_stage("bookmark import: popping folder menu");
        folder_menu->popup(origin.mapToGlobal(QPoint { 80, 80 }));
        QApplication::processEvents();
        log_harness_stage("bookmark import: folder menu is open");
        if (make_active_after_menu_open)
            Application::the().set_active_window(*make_active_after_menu_open);
        QMenu* containing_menu = nullptr;
        auto* action = find_folder_menu_action(*folder_menu, target_id, label, containing_menu);
        if (!action) {
            folder_menu->close();
            QApplication::processEvents();
            return false;
        }
        VERIFY(containing_menu);
        VERIFY(containing_menu->isVisible());
        VERIFY(action->isEnabled());
        auto source_folder_id = ak_string_from_qstring(target_id);
        auto source_folder = WebView::Application::bookmark_store().find_item_by_id(source_folder_id.bytes_as_string_view());
        VERIFY(source_folder.has_value() && source_folder->is_folder());
        auto foreground_stack_action = find_folder_menu_action(*folder_menu, target_id, QStringLiteral("Open Folder as Stack in Foreground"), containing_menu);
        auto background_stack_action = find_folder_menu_action(*folder_menu, target_id, QStringLiteral("Open Folder as Stack in Background"), containing_menu);
        VERIFY(foreground_stack_action && background_stack_action);
        auto const& menu_actions = containing_menu->actions();
        auto foreground_action_index = menu_actions.indexOf(foreground_stack_action);
        auto background_action_index = menu_actions.indexOf(background_stack_action);
        int previous_child_index = -1;
        for (auto const& child : source_folder->folder().children) {
            auto child_id = qstring_from_ak_string(child.id);
            QAction* child_action = nullptr;
            for (auto* candidate : menu_actions) {
                auto candidate_id = candidate->property("id").toString();
                // Nested folder IDs live on the QMenu object; Qt's menuAction
                // does not inherit the submenu's dynamic properties.
                if (candidate_id.isEmpty() && candidate->menu())
                    candidate_id = candidate->menu()->property("id").toString();
                if (candidate_id == child_id) {
                    child_action = candidate;
                    break;
                }
            }
            VERIFY(child_action);
            auto child_index = menu_actions.indexOf(child_action);
            VERIFY(child_index > previous_child_index);
            VERIFY(foreground_action_index < child_index);
            VERIFY(background_action_index < child_index);
            previous_child_index = child_index;
        }
        // Large folders use QMenu's scroll arrows; selecting the final
        // command first scrolls it into the visible action area.
        containing_menu->setActiveAction(action);
        QApplication::processEvents();
        VERIFY(containing_menu->actionGeometry(action).intersects(containing_menu->rect()));
        auto* active_window_at_action_dispatch = Application::the().active_window_if_any();
        if (make_active_after_menu_open)
            VERIFY(active_window_at_action_dispatch == make_active_after_menu_open);
        bool action_triggered = false;
        QObject::connect(action, &QAction::triggered, containing_menu, [&] { action_triggered = true; });
        log_harness_stage("bookmark import: clicking folder action");
        click_action(*containing_menu, *action);
        log_harness_stage("bookmark import: folder action click returned");
        VERIFY(action_triggered);
        folder_menu->close();
        QApplication::processEvents();
        log_harness_stage("bookmark import: folder menu closed");
        return true;
    }

    static void activate_empty_folder_context_action(BrowserWindow& origin, String const& folder_id)
    {
        auto folder = WebView::Application::bookmark_store().find_item_by_id(folder_id);
        VERIFY(folder.has_value() && folder->is_folder());
        auto* tab = origin.current_tab();
        VERIFY(tab);
        QTimer::singleShot(0, &origin, [] {
            log_harness_stage("bookmark context: dismiss timer fired");
            auto& menu = active_menu();
            auto* action = action_named(menu, "Open Folder as Stack in Background");
            VERIFY(action);
            action->trigger();
            menu.close();
        });
        log_harness_stage("bookmark context: entering production blocking context menu");
        tab->bookmarks_bar().show_context_menu(origin.mapToGlobal(QPoint { 100, 100 }), folder, {}, {});
        log_harness_stage("bookmark context: production context menu returned");
        QApplication::processEvents();
    }

    static void activate_bookmark_stack_as_folder(BrowserWindow& window, WebView::StackId stack_id, Function<void(BookmarkDialog&)> before_accept = {})
    {
        bool action_clicked = false;
        QTimer::singleShot(0, &window, [&] {
            auto& menu = active_menu();
            auto* action = menu.findChild<QAction*>("BookmarkStackAsFolderAction");
            VERIFY(action && action->isEnabled());
            VERIFY(action->text() == (window.is_private() == WebView::IsPrivate::Yes ? QStringLiteral("Bookmark Stack to Shared Bookmarks…") : QStringLiteral("Bookmark Stack as Folder…")));
            click_action(menu, *action);
            action_clicked = true;
        });
        window.show_model_item_context_menu(WebView::ModelItemId::stack(stack_id), window.mapToGlobal(QPoint { 80, 80 }));
        VERIFY(action_clicked);
        auto* dialog_base = window.findChild<QDialog*>("LadybirdBookmarkDialog");
        VERIFY(dialog_base);
        auto* dialog = static_cast<BookmarkDialog*>(dialog_base);
        if (before_accept)
            before_accept(*dialog);
        dialog->accept();
        QApplication::processEvents();
    }

    static void verify_bookmark_stack_export(BrowserWindow& window, WebView::StackId stack_id)
    {
        auto& store = WebView::Application::bookmark_store();
        auto& model = window.session().tab_model();
        auto& registry = window.session().tab_host_registry();
        auto old_hosts = registry.host_count();
        auto old_active = model.active_tab(window.m_logical_window_id);
        auto old_counts = model.lifecycle_counts();
        auto old_root_count = store.root_items().size();

        activate_bookmark_stack_as_folder(window, stack_id, [](BookmarkDialog& dialog) {
            auto* title = dialog.findChild<QLineEdit*>();
            VERIFY(title);
            title->setText("Harness exported stack");
        });

        VERIFY(store.root_items().size() == old_root_count + 1);
        auto const& folder = store.root_items().last();
        VERIFY(folder.is_folder());
        VERIFY(folder.folder().title == "Harness exported stack"sv);
        auto expected_children = model.children(window.m_logical_window_id, stack_id);
        Vector<WebView::SessionTabId> leaves;
        Vector<WebView::ModelItemId> pending;
        for (auto it = expected_children.rbegin(); it != expected_children.rend(); ++it)
            pending.append(*it);
        while (!pending.is_empty()) {
            auto item = pending.take_last();
            if (item.kind == WebView::ModelItemId::Kind::Tab) {
                leaves.append(WebView::SessionTabId { item.value });
                continue;
            }
            auto children = model.children(window.m_logical_window_id, WebView::StackId { item.value });
            for (auto it = children.rbegin(); it != children.rend(); ++it)
                pending.append(*it);
        }
        VERIFY(folder.folder().children.size() == leaves.size());
        for (size_t i = 0; i < leaves.size(); ++i) {
            auto const* record = model.tab(leaves[i]);
            VERIFY(record);
            auto const& bookmark = folder.folder().children[i].bookmark();
            VERIFY(bookmark.url == record->url);
            if (record->title.is_empty())
                VERIFY(!bookmark.title.has_value());
            else
                VERIFY(bookmark.title == record->title);
        }
        VERIFY(registry.host_count() == old_hosts);
        VERIFY(model.active_tab(window.m_logical_window_id) == old_active);
        VERIFY(model.lifecycle_counts().live_tab_count == old_counts.live_tab_count);
        VERIFY(model.lifecycle_counts().dormant_tab_count == old_counts.dormant_tab_count);

        auto exported_id = folder.id;
        auto stale_stack_id = MUST(window.create_nested_stack(stack_id, "Harness stale export"_string));
        auto before_stale_count = store.root_items().size();
        activate_bookmark_stack_as_folder(window, stale_stack_id, [&](BookmarkDialog&) {
            MUST(model.ungroup_stack(stale_stack_id));
        });
        VERIFY(store.root_items().size() == before_stale_count);
        VERIFY(!model.stack(stale_stack_id));
        VERIFY(registry.host_count() == old_hosts);
        VERIFY(model.active_tab(window.m_logical_window_id) == old_active);
        VERIFY(model.lifecycle_counts().live_tab_count == old_counts.live_tab_count);
        store.remove_item(exported_id);
    }

    static void verify_copy_stack_urls(BrowserWindow& window, WebView::StackId stack_id)
    {
        auto& model = window.session().tab_model();
        auto& registry = window.session().tab_host_registry();
        auto before_hosts = registry.host_count();
        auto before_active = model.active_tab(window.m_logical_window_id);
        auto before_selected = model.selected_tab(window.m_logical_window_id);
        auto before_lifecycle = model.lifecycle_counts();
        auto before_revision = model.revision();

        Vector<WebView::ModelItemId> pending;
        auto children = model.children(window.m_logical_window_id, stack_id);
        for (auto it = children.rbegin(); it != children.rend(); ++it)
            pending.append(*it);
        Vector<WebView::SessionTabId> ordered_leaves;
        while (!pending.is_empty()) {
            auto item = pending.take_last();
            if (item.kind == WebView::ModelItemId::Kind::Tab) {
                ordered_leaves.append(WebView::SessionTabId { item.value });
                continue;
            }
            auto nested_children = model.children(window.m_logical_window_id, WebView::StackId { item.value });
            for (auto it = nested_children.rbegin(); it != nested_children.rend(); ++it)
                pending.append(*it);
        }
        VERIFY(!ordered_leaves.is_empty());
        StringBuilder expected_text;
        for (size_t i = 0; i < ordered_leaves.size(); ++i) {
            auto const* record = model.tab(ordered_leaves[i]);
            VERIFY(record);
            if (i != 0)
                expected_text.append('\n');
            expected_text.append(record->url.serialize());
        }

        bool action_triggered = false;
        QTimer::singleShot(0, &window, [&] {
            auto& menu = active_menu();
            auto* action = menu.findChild<QAction*>("CopyStackURLsAction");
            VERIFY(action && action->text() == QStringLiteral("Copy Stack URLs"));
            QObject::connect(action, &QAction::triggered, &menu, [&] { action_triggered = true; });
            click_action(menu, *action);
        });
        window.show_model_item_context_menu(WebView::ModelItemId::stack(stack_id), window.mapToGlobal(QPoint { 80, 80 }));
        VERIFY(action_triggered);
        VERIFY(QApplication::clipboard()->text() == qstring_from_ak_string(MUST(expected_text.to_string())));
        VERIFY(registry.host_count() == before_hosts);
        VERIFY(model.active_tab(window.m_logical_window_id) == before_active);
        VERIFY(model.selected_tab(window.m_logical_window_id) == before_selected);
        VERIFY(model.lifecycle_counts().live_tab_count == before_lifecycle.live_tab_count);
        VERIFY(model.lifecycle_counts().dormant_tab_count == before_lifecycle.dormant_tab_count);
        VERIFY(model.revision() == before_revision);

        auto temporary_stack_result = window.create_nested_stack(stack_id, "Temporary stale copy target"_string);
        VERIFY(!temporary_stack_result.is_error());
        auto stale_stack_id = temporary_stack_result.release_value();
        auto clipboard_before_stale = QApplication::clipboard()->text();
        auto hosts_before_stale = registry.host_count();
        auto active_before_stale = model.active_tab(window.m_logical_window_id);
        auto lifecycle_before_stale = model.lifecycle_counts();
        auto revision_before_stale = model.revision();
        bool stale_action_triggered = false;
        QTimer::singleShot(0, &window, [stale_stack_id, &window, &stale_action_triggered] {
            auto& menu = active_menu();
            auto* action = menu.findChild<QAction*>("CopyStackURLsAction");
            VERIFY(action);
            QObject::connect(action, &QAction::triggered, &menu, [&] { stale_action_triggered = true; });
            MUST(window.session().tab_model().ungroup_stack(stale_stack_id));
            click_action(menu, *action);
        });
        window.show_model_item_context_menu(WebView::ModelItemId::stack(stale_stack_id), window.mapToGlobal(QPoint { 80, 80 }));
        VERIFY(stale_action_triggered);
        VERIFY(!model.stack(stale_stack_id));
        VERIFY(QApplication::clipboard()->text() == clipboard_before_stale);
        VERIFY(registry.host_count() == hosts_before_stale);
        VERIFY(model.active_tab(window.m_logical_window_id) == active_before_stale);
        VERIFY(model.lifecycle_counts().live_tab_count == lifecycle_before_stale.live_tab_count);
        VERIFY(model.lifecycle_counts().dormant_tab_count == lifecycle_before_stale.dormant_tab_count);
        VERIFY(model.revision() == revision_before_stale + 1); // Only the deliberate test ungroup changed the model.
    }

    static void verify_bookmark_stack_imports(BrowserWindow& window)
    {
        log_harness_stage("bookmark import: entered fixture");
        auto& bookmark_store = WebView::Application::bookmark_store();
        auto& model = window.session().tab_model();
        auto& registry = window.session().tab_host_registry();
        auto before_active = model.active_tab(window.m_logical_window_id);
        auto before_hosts = registry.host_count();
        auto before_live = model.lifecycle_counts().live_tab_count;
        VERIFY(before_hosts >= 3);
        VERIFY(before_live >= 3);
        Vector<WebView::SessionTabId> existing_live_ids;
        for (int index = 0; index < window.tab_count(); ++index) {
            auto id = window.m_tabs_container->id_at_index(static_cast<size_t>(index));
            if (!id.has_value())
                continue;
            auto const* record = model.tab(id.value());
            if (record && record->lifecycle == WebView::TabLifecycle::Live)
                existing_live_ids.append(id.value());
        }
        VERIFY(existing_live_ids.size() >= 3);
        auto verify_existing_hosts = [&] {
            for (auto id : existing_live_ids) {
                auto const* record = model.tab(id);
                VERIFY(record && record->lifecycle == WebView::TabLifecycle::Live);
                VERIFY(registry.host(id));
            }
        };

        Vector<String> created_folder_ids;
        ScopeGuard cleanup = [&] {
            for (auto const& id : created_folder_ids)
                bookmark_store.remove_item(id);
        };

        auto prefix = ak_string_from_qstring(qEnvironmentVariable("LADYBIRD_TAB_IMPORT_URL_PREFIX"));
        VERIFY(!prefix.is_empty());
        auto import_url = [&](StringView path) {
            auto serialized = MUST(String::formatted("{}{}", prefix, path));
            return parse_url(serialized.bytes_as_string_view());
        };
        JsonArray imported_items;
        auto nested_id = "harness-nested-root"_string;
        JsonArray nested_import_children;
        auto duplicate_url = import_url("nested/duplicate"sv);
        nested_import_children.must_append(bookmark_leaf_json("harness-duplicate-a"sv, duplicate_url, "Duplicate A"sv));
        JsonArray nested_child_items;
        nested_child_items.must_append(bookmark_leaf_json("harness-duplicate-b"sv, duplicate_url, "Duplicate B"sv));
        auto nested_folder_id = "harness-nested-child"_string;
        nested_import_children.must_append(bookmark_folder_json(nested_folder_id, "Harness nested child"sv, move(nested_child_items)));
        nested_import_children.must_append(bookmark_leaf_json("harness-nested-last"sv, import_url("nested/last"sv), "Last"sv));
        imported_items.must_append(bookmark_folder_json(nested_id, "Harness nested import root"sv, move(nested_import_children)));

        auto empty_id = "harness-empty"_string;
        auto context_id = "harness-context-empty"_string;
        auto ownership_id = "harness-captured-window-empty"_string;
        auto reopened_scope_id = "harness-reopened-scope-empty"_string;
        auto closed_origin_id = "harness-closed-origin-empty"_string;
        imported_items.must_append(bookmark_folder_json(empty_id, "Harness empty import"sv, {}));
        imported_items.must_append(bookmark_folder_json(context_id, "Harness context-menu empty import"sv, {}));
        imported_items.must_append(bookmark_folder_json(ownership_id, "Harness captured-window empty import"sv, {}));
        imported_items.must_append(bookmark_folder_json(reopened_scope_id, "Harness reopened-menu-scope empty import"sv, {}));
        imported_items.must_append(bookmark_folder_json(closed_origin_id, "Harness closed-origin empty import"sv, {}));

        auto background_id = "harness-large-background"_string;
        JsonArray background_import_children;
        for (size_t i = 0; i < 420; ++i) {
            auto path = MUST(String::formatted("background/{}", i));
            auto id = MUST(String::formatted("harness-background-{}", i));
            auto title = MUST(String::formatted("Background {}", i));
            background_import_children.must_append(bookmark_leaf_json(id, import_url(path.bytes_as_string_view()), title));
        }
        imported_items.must_append(bookmark_folder_json(background_id, "Harness large background import"sv, move(background_import_children)));

        auto foreground_id = "harness-large-foreground"_string;
        JsonArray foreground_import_children;
        for (size_t i = 0; i < 420; ++i) {
            auto path = MUST(String::formatted("foreground/{}", i));
            auto id = MUST(String::formatted("harness-foreground-{}", i));
            auto title = MUST(String::formatted("Foreground {}", i));
            foreground_import_children.must_append(bookmark_leaf_json(id, import_url(path.bytes_as_string_view()), title));
        }
        imported_items.must_append(bookmark_folder_json(foreground_id, "Harness large foreground import"sv, move(foreground_import_children)));

        // Import the fixture tree in one store update. Repeated add_bookmark()
        // calls persist and rebuild the full bookmark menus on every leaf.
        log_harness_stage("bookmark import: importing constructed tree once");
        bookmark_store.import_items(imported_items);
        VERIFY(!bookmark_store.root_items().is_empty());
        auto captured_window_folder = bookmark_store.find_item_by_id(ownership_id);
        VERIFY(captured_window_folder.has_value() && captured_window_folder->is_folder());
        VERIFY(captured_window_folder->folder().title == "Harness captured-window empty import"sv);
        created_folder_ids.append(bookmark_store.root_items().last().id);
        verify_lazy_bookmark_menu_population(window, bookmark_store.root_items().last().id, nested_id, nested_folder_id, "harness-duplicate-b"sv);
        log_harness_stage("bookmark import: tree import completed");

        {
            log_harness_stage("bookmark import: starting origin-window folder menu action");
            BrowserWindow other_window({}, BrowserWindow::IsPopupWindow::Yes, window.is_private(), nullptr, {}, {});
            auto& application = Application::the();
            VERIFY(activate_bookmark_folder_action(window, ownership_id, WebView::BookmarkFolderStackOpenMode::Background, &other_window));
            application.set_active_window(window);
            VERIFY(stack_named(model, window.m_logical_window_id, "Harness captured-window empty import"sv).has_value());
            VERIFY(!stack_named(model, other_window.m_logical_window_id, "Harness captured-window empty import"sv).has_value());
            VERIFY(registry.host_count() == before_hosts);
            VERIFY(model.active_tab(window.m_logical_window_id) == before_active);
            VERIFY(model.lifecycle_counts().live_tab_count == before_live);
            log_harness_stage("bookmark import: origin-window folder menu action completed");

            QMenu reopened_menu_scope;
            auto old_token = application.begin_bookmark_folder_action_scope(&reopened_menu_scope, &window);
            bool stale_cleanup_ran = false;
            QTimer::singleShot(0, &reopened_menu_scope, [old_token, &stale_cleanup_ran] {
                Application::the().end_bookmark_folder_action_scope(old_token);
                stale_cleanup_ran = true;
            });
            auto reopened_token = application.begin_bookmark_folder_action_scope(&reopened_menu_scope, &other_window);
            QApplication::processEvents();
            VERIFY(stale_cleanup_ran);
            static_cast<WebView::Application const&>(application).open_bookmark_folder_as_stack(reopened_scope_id, WebView::BookmarkFolderStackOpenMode::Background);
            VERIFY(stack_named(model, other_window.m_logical_window_id, "Harness reopened-menu-scope empty import"sv).has_value());
            VERIFY(!stack_named(model, window.m_logical_window_id, "Harness reopened-menu-scope empty import"sv).has_value());
            application.end_bookmark_folder_action_scope(reopened_token);
        }
        {
            auto* closing_window = new BrowserWindow({}, BrowserWindow::IsPopupWindow::Yes, window.is_private(), nullptr, {}, {});
            auto closed_token = Application::the().begin_bookmark_folder_action_scope(closing_window, closing_window);
            delete closing_window;
            static_cast<WebView::Application const&>(Application::the()).open_bookmark_folder_as_stack(closed_origin_id, WebView::BookmarkFolderStackOpenMode::Background);
            VERIFY(!stack_named(model, window.m_logical_window_id, "Harness closed-origin empty import"sv).has_value());
            Application::the().end_bookmark_folder_action_scope(closed_token);
        }

        VERIFY(Application::the().active_window_if_any() == &window);
        VERIFY(activate_bookmark_folder_action(window, nested_folder_id, WebView::BookmarkFolderStackOpenMode::Background));
        auto nested_action_stack = stack_named(model, window.m_logical_window_id, "Harness nested child"sv);
        VERIFY(nested_action_stack.has_value());
        auto nested_action_children = model.children(window.m_logical_window_id, nested_action_stack.value());
        VERIFY(nested_action_children.size() == 1);
        auto const* nested_action_record = model.tab(WebView::SessionTabId { nested_action_children[0].value });
        VERIFY(nested_action_record && nested_action_record->url == duplicate_url);
        VERIFY(registry.host_count() == before_hosts);
        VERIFY(model.active_tab(window.m_logical_window_id) == before_active);
        VERIFY(activate_bookmark_folder_action(window, nested_id, WebView::BookmarkFolderStackOpenMode::Background));
        auto nested_stack_id = stack_named(model, window.m_logical_window_id, "Harness nested import root"sv);
        VERIFY(nested_stack_id.has_value());
        VERIFY(model.active_tab(window.m_logical_window_id) == before_active);
        VERIFY(registry.host_count() == before_hosts);
        VERIFY(model.lifecycle_counts().live_tab_count == before_live);
        verify_existing_hosts();
        auto nested_children = model.children(window.m_logical_window_id, nested_stack_id.value());
        VERIFY(nested_children.size() == 3);
        VERIFY(nested_children[0].kind == WebView::ModelItemId::Kind::Tab);
        VERIFY(nested_children[1].kind == WebView::ModelItemId::Kind::Stack);
        VERIFY(nested_children[2].kind == WebView::ModelItemId::Kind::Tab);
        auto const* duplicate_a = model.tab(WebView::SessionTabId { nested_children[0].value });
        auto const* duplicate_c = model.tab(WebView::SessionTabId { nested_children[2].value });
        VERIFY(duplicate_a && duplicate_c);
        VERIFY(duplicate_a->url == duplicate_url);
        VERIFY(duplicate_c->url == import_url("nested/last"sv));
        auto nested_children_ids = model.children(window.m_logical_window_id, WebView::StackId { nested_children[1].value });
        VERIFY(nested_children_ids.size() == 1);
        auto const* duplicate_b = model.tab(WebView::SessionTabId { nested_children_ids[0].value });
        VERIFY(duplicate_b && duplicate_b->url == duplicate_a->url);
        verify_bookmark_stack_export(window, nested_stack_id.value());
        verify_copy_stack_urls(window, nested_stack_id.value());

        VERIFY(activate_bookmark_folder_action(window, empty_id, WebView::BookmarkFolderStackOpenMode::Background));
        auto empty_stack_id = stack_named(model, window.m_logical_window_id, "Harness empty import"sv);
        VERIFY(empty_stack_id.has_value());
        VERIFY(model.children(window.m_logical_window_id, empty_stack_id.value()).is_empty());
        VERIFY(registry.host_count() == before_hosts);
        VERIFY(model.active_tab(window.m_logical_window_id) == before_active);
        verify_existing_hosts();

        activate_empty_folder_context_action(window, context_id);
        auto context_stack_id = stack_named(model, window.m_logical_window_id, "Harness context-menu empty import"sv);
        VERIFY(context_stack_id.has_value());
        VERIFY(model.children(window.m_logical_window_id, context_stack_id.value()).is_empty());
        VERIFY(registry.host_count() == before_hosts);
        VERIFY(model.active_tab(window.m_logical_window_id) == before_active);

        VERIFY(activate_bookmark_folder_action(window, background_id, WebView::BookmarkFolderStackOpenMode::Background));
        auto background_stack_id = stack_named(model, window.m_logical_window_id, "Harness large background import"sv);
        VERIFY(background_stack_id.has_value());
        auto background_children = model.children(window.m_logical_window_id, background_stack_id.value());
        VERIFY(background_children.size() == 420);
        VERIFY(model.descendant_count(background_stack_id.value()) == 420);
        for (size_t i = 0; i < background_children.size(); ++i) {
            VERIFY(background_children[i].kind == WebView::ModelItemId::Kind::Tab);
            auto const* record = model.tab(WebView::SessionTabId { background_children[i].value });
            VERIFY(record && record->lifecycle == WebView::TabLifecycle::Dormant);
            auto expected_path = MUST(String::formatted("background/{}", i));
            VERIFY(record->url == import_url(expected_path.bytes_as_string_view()));
        }
        VERIFY(registry.host_count() == before_hosts);
        VERIFY(model.active_tab(window.m_logical_window_id) == before_active);
        VERIFY(model.lifecycle_counts().live_tab_count == before_live);
        verify_existing_hosts();

        VERIFY(activate_bookmark_folder_action(window, foreground_id, WebView::BookmarkFolderStackOpenMode::Foreground));
        auto foreground_stack_id = stack_named(model, window.m_logical_window_id, "Harness large foreground import"sv);
        VERIFY(foreground_stack_id.has_value());
        auto foreground_children = model.children(window.m_logical_window_id, foreground_stack_id.value());
        VERIFY(foreground_children.size() == 420);
        VERIFY(registry.host_count() == before_hosts + 1);
        VERIFY(model.lifecycle_counts().live_tab_count == before_live + 1);
        verify_existing_hosts();
        auto const* activated_record = model.tab(WebView::SessionTabId { foreground_children[0].value });
        VERIFY(activated_record);
        VERIFY(model.active_tab(window.m_logical_window_id) == activated_record->id);
        VERIFY(activated_record->lifecycle == WebView::TabLifecycle::Live);
        for (size_t i = 1; i < foreground_children.size(); ++i) {
            auto const* record = model.tab(WebView::SessionTabId { foreground_children[i].value });
            VERIFY(record && record->lifecycle == WebView::TabLifecycle::Dormant);
        }
        auto serialized = window.session().session_store->load_tab_model_snapshot(window.m_logical_window_id);
        VERIFY(!serialized.is_error() && serialized.value().has_value());
        auto persisted_snapshot = WebView::TabModelSnapshot::decode(serialized.value()->bytes_as_string_view());
        VERIFY(!persisted_snapshot.is_error());
        VERIFY(persisted_snapshot.value().tabs.size() == static_cast<size_t>(window.tab_count()));
        auto persisted_foreground_stack = false;
        for (auto const& stack : persisted_snapshot.value().stacks) {
            if (stack.stack.id == foreground_stack_id.value()) {
                persisted_foreground_stack = true;
                VERIFY(stack.children.size() == 420);
            }
        }
        VERIFY(persisted_foreground_stack);

        auto* old_imported_root = bookmark_toolbar_menu_for_id(window, created_folder_ids.last());
        VERIFY(old_imported_root);
        old_imported_root->popup(window.mapToGlobal(QPoint { 80, 80 }));
        QApplication::processEvents();
        auto* old_nested_menu = find_folder_submenu(*old_imported_root, qstring_from_ak_string(nested_id));
        VERIFY(old_nested_menu);
        old_nested_menu->popup(window.mapToGlobal(QPoint { 80, 80 }));
        QApplication::processEvents();
        QPointer<QMenu> stale_nested_menu(old_nested_menu);
        QMenu* stale_action_menu = nullptr;
        QPointer<QAction> stale_stack_action = find_folder_menu_action(*old_nested_menu, qstring_from_ak_string(nested_id), QStringLiteral("Open Folder as Stack in Background"), stale_action_menu);
        VERIFY(stale_stack_action && stale_action_menu);
        old_nested_menu->close();
        old_imported_root->close();
        QApplication::processEvents();
        auto revision_before_bookmark_removal = model.revision();
        auto stacks_before_bookmark_removal = model.stack_count();
        bookmark_store.remove_item(nested_id);
        VERIFY(stale_nested_menu && stale_stack_action);
        if (stale_stack_action)
            stale_stack_action->trigger();
        VERIFY(model.revision() == revision_before_bookmark_removal);
        VERIFY(model.stack_count() == stacks_before_bookmark_removal);
        auto* current_imported_root = bookmark_toolbar_menu_for_id(window, created_folder_ids.last());
        VERIFY(current_imported_root && current_imported_root != old_imported_root);
        current_imported_root->popup(window.mapToGlobal(QPoint { 80, 80 }));
        QApplication::processEvents();
        VERIFY(!find_folder_submenu(*current_imported_root, qstring_from_ak_string(nested_id)));
        current_imported_root->close();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QApplication::processEvents();
        VERIFY(!stale_nested_menu);
        outln("PASS: BrowserWindow bookmark-stack dispatch preserved existing live hosts; nested duplicates, empty folders, 420-leaf background and foreground imports matched ordered model metadata.");
    }

    static void wait_for_live_pages_to_settle(BrowserWindow& window)
    {
        constexpr auto idle_interval = std::chrono::milliseconds(250);
        constexpr auto maximum_wait = std::chrono::seconds(15);
        auto const deadline = Clock::now() + maximum_wait;
        Optional<Clock::time_point> idle_since;
        log_harness_stage("waiting for materialized pages to finish loading and reach a 250ms idle interval before steady-state tab-strip measurements");

        while (Clock::now() < deadline) {
            QApplication::processEvents();

            bool any_page_unsettled = false;
            for (int index = 0; index < window.tab_count(); ++index) {
                auto* tab = window.tab_at(index);
                if (tab && (!tab->is_loaded() || tab->is_loading())) {
                    any_page_unsettled = true;
                    break;
                }
            }

            if (any_page_unsettled) {
                idle_since.clear();
            } else if (!idle_since.has_value()) {
                idle_since = Clock::now();
            } else if (Clock::now() - idle_since.value() >= idle_interval) {
                log_harness_stage("live pages settled; starting post-load steady-state tab-strip measurements");
                return;
            }

            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }

        log_harness_stage("timed out waiting for live page load/idle gate before scroll measurements");
        VERIFY_NOT_REACHED();
    }

    struct PresentationSamples {
        Vector<double> accordion;
        Vector<double> compact;
        Vector<double> popup;
        Vector<double> popup_open;
    };

    static PresentationSamples measure_stack_presentations(BrowserWindow& window, WebView::StackId stack_id)
    {
        auto& model = window.session().tab_model();
        auto& registry = window.session().tab_host_registry();
        auto& strip = window.m_tabs_container->tab_strip();
        auto hosts_before = registry.host_count();
        auto dormant_before = model.lifecycle_counts().dormant_tab_count;
        auto const* stack = model.stack(stack_id);
        VERIFY(stack);
        if (stack->collapsed)
            MUST(model.set_collapsed(stack_id, false));
        auto descendants = model.descendant_count(stack_id);
        PresentationSamples samples;

        strip.set_stack_presentation(TabStackStrip::StackPresentation::Accordion);
        QApplication::processEvents();
        VERIFY(!strip.secondary_strip().isVisible());
        // An expanded stack lists every descendant inline, so the projection covers the whole window.
        auto expanded_projection_count = strip.primary_strip().projection_count();
        VERIFY(expanded_projection_count >= descendants);
        outln("accordion root strip: projection_count={} stack_descendants={}", expanded_projection_count, descendants);
        samples.accordion = measure_scroll_repaint(strip.primary_strip(), TabStripView::Axis::Horizontal, 60);
        MUST(model.set_collapsed(stack_id, true));
        QApplication::processEvents();
        auto collapsed_projection_count = strip.primary_strip().projection_count();
        VERIFY(descendants == 0 || collapsed_projection_count < expanded_projection_count);
        MUST(model.set_collapsed(stack_id, false));

        strip.set_stack_presentation(TabStackStrip::StackPresentation::Compact);
        QApplication::processEvents();
        VERIFY(!strip.secondary_strip().isVisible());
        samples.compact = measure_scroll_repaint(strip.primary_strip(), TabStripView::Axis::Horizontal, 60);
        for (size_t i = 0; i < 10; ++i) {
            auto start = Clock::now();
            strip.show_compact_stack_popup(stack_id);
            QApplication::processEvents();
            samples.popup_open.append(std::chrono::duration<double, std::milli>(Clock::now() - start).count());
            auto* popup_strip = strip.compact_stack_popup_strip();
            VERIFY(popup_strip);
            VERIFY(popup_strip->projection_count() >= descendants);
            if (i == 0) {
                outln("compact stack popup: projection_count={} stack_descendants={}", popup_strip->projection_count(), descendants);
                samples.popup = measure_scroll_repaint(*popup_strip, TabStripView::Axis::Vertical, 60);
            }
            strip.close_compact_stack_popup();
            QApplication::processEvents();
        }

        strip.set_stack_presentation(TabStackStrip::StackPresentation::TwoLevel);
        QApplication::processEvents();
        VERIFY(registry.host_count() == hosts_before);
        VERIFY(model.lifecycle_counts().dormant_tab_count == dormant_before);
        outln("PASS: accordion and compact stack presentations listed all {} stack tabs without creating hosts.", descendants);
        return samples;
    }

    static void verify_thousand_leaf_folder_stacks(BrowserWindow& window)
    {
        auto& model = window.session().tab_model();
        auto& registry = window.session().tab_host_registry();
        auto& bookmark_store = WebView::Application::bookmark_store();
        auto prefix = ak_string_from_qstring(qEnvironmentVariable("LADYBIRD_TAB_IMPORT_URL_PREFIX"));
        VERIFY(!prefix.is_empty());

        JsonArray items;
        for (auto mode : { "foreground"sv, "background"sv }) {
            JsonArray children;
            for (size_t i = 0; i < 1000; ++i) {
                auto url_text = MUST(String::formatted("{}{}/thousand/{}", prefix, mode, i));
                auto url = parse_url(url_text.bytes_as_string_view());
                children.must_append(bookmark_leaf_json(MUST(String::formatted("harness-thousand-{}-{}", mode, i)), url, MUST(String::formatted("Thousand {} {}", mode, i))));
            }
            items.must_append(bookmark_folder_json(MUST(String::formatted("harness-thousand-{}", mode)), MUST(String::formatted("Harness thousand {}", mode)), move(children)));
        }
        bookmark_store.import_items(items);

        for (auto mode : { WebView::BookmarkFolderStackOpenMode::Background, WebView::BookmarkFolderStackOpenMode::Foreground }) {
            bool foreground = mode == WebView::BookmarkFolderStackOpenMode::Foreground;
            auto hosts_before = registry.host_count();
            auto live_before = model.lifecycle_counts().live_tab_count + model.lifecycle_counts().loading_tab_count;
            auto dormant_before = model.lifecycle_counts().dormant_tab_count;
            auto tabs_before = window.tab_count();
            auto start = Clock::now();
            window.open_bookmark_folder_as_stack(foreground ? "harness-thousand-foreground"_string : "harness-thousand-background"_string, mode);
            auto import_ms = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
            QApplication::processEvents();
            auto settle_ms = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
            auto stack = stack_named(model, window.m_logical_window_id, foreground ? "Harness thousand foreground"sv : "Harness thousand background"sv);
            VERIFY(stack.has_value());
            VERIFY(model.children(window.m_logical_window_id, stack.value()).size() == 1000);
            VERIFY(window.tab_count() == tabs_before + 1000);
            auto counts = model.lifecycle_counts();
            auto live_after = counts.live_tab_count + counts.loading_tab_count;
            if (foreground) {
                VERIFY(registry.host_count() <= hosts_before + 1);
                VERIFY(live_after <= live_before + 1);
                VERIFY(counts.dormant_tab_count + 1 >= dormant_before + 1000);
            } else {
                VERIFY(registry.host_count() == hosts_before);
                VERIFY(live_after == live_before);
                VERIFY(counts.dormant_tab_count == dormant_before + 1000);
            }
            outln("folder-of-1000 {} import: open_bookmark_folder_as_stack={:.2}ms with_event_processing={:.2}ms new_hosts={} total_tabs={}",
                foreground ? "foreground"sv : "background"sv, import_ms, settle_ms, registry.host_count() - hosts_before, window.tab_count());
        }
        outln("PASS: 1,000-leaf folders opened as stacks with 0 background and <=1 foreground live pages.");

        // Drag semantics on dormant tabs: a dwell over a tab stacks the two, and a drop beside an item in another
        // parent moves the tab out of its stack. Neither creates a host.
        auto background_stack = stack_named(model, window.m_logical_window_id, "Harness thousand background"sv).value();
        auto children = model.children(window.m_logical_window_id, background_stack);
        auto hosts_before = registry.host_count();
        auto stacks_before = model.stack_count();
        auto revision_before = model.revision();
        size_t group_deltas = 0;
        auto observer_result = model.add_change_observer([&](auto const&) { ++group_deltas; });
        VERIFY(!observer_result.is_error());
        auto observer_id = observer_result.release_value();
        TabStackDragIntent::DropIntent group {
            .kind = TabStackDragIntent::DropKind::Group,
            .source = children[0],
            .target = children[1],
            .source_window = window.m_logical_window_id,
            .target_window = window.m_logical_window_id,
            .side = TabStackDragIntent::Side::After,
        };
        window.handle_tab_stack_drop_intent(group);
        model.remove_change_observer(observer_id);
        VERIFY(model.stack_count() == stacks_before + 1);
        VERIFY(model.revision() == revision_before + 1);
        VERIFY(group_deltas == 1);
        auto const* grouped_target = model.tab(children[1].value);
        VERIFY(grouped_target && grouped_target->parent_stack.has_value() && grouped_target->parent_stack.value() != background_stack);
        auto new_stack = grouped_target->parent_stack.value();
        auto new_children = model.children(window.m_logical_window_id, new_stack);
        VERIFY(new_children.size() == 2 && new_children[0] == children[1] && new_children[1] == children[0]);
        VERIFY(model.stack(new_stack)->parent_stack == Optional<WebView::StackId> { background_stack });

        TabStackDragIntent::DropIntent move_out {
            .kind = TabStackDragIntent::DropKind::Reorder,
            .source = children[2],
            .target = WebView::ModelItemId::stack(background_stack),
            .source_window = window.m_logical_window_id,
            .target_window = window.m_logical_window_id,
            .side = TabStackDragIntent::Side::After,
        };
        window.handle_tab_stack_drop_intent(move_out);
        auto const* moved = model.tab(children[2].value);
        VERIFY(moved && !moved->parent_stack.has_value());
        auto roots = model.children(window.m_logical_window_id);
        auto stack_position = roots.find_first_index(WebView::ModelItemId::stack(background_stack));
        VERIFY(stack_position.has_value() && stack_position.value() + 1 < roots.size() && roots[stack_position.value() + 1] == children[2]);
        VERIFY(registry.host_count() == hosts_before);
        outln("PASS: dwell-dropping a tab on a tab created a stack, and dropping beside a root item moved a tab out of its stack, without hosts.");
    }

    static void verify_bookmark_import_scale(BrowserWindow& window)
    {
        constexpr size_t leaf_count = 3000;
        auto& model = window.session().tab_model();
        auto& registry = window.session().tab_host_registry();
        auto& bookmark_store = WebView::Application::bookmark_store();
        auto prefix = ak_string_from_qstring(qEnvironmentVariable("LADYBIRD_TAB_IMPORT_URL_PREFIX"));
        VERIFY(!prefix.is_empty());

        JsonArray imported_folders;
        for (auto mode : { "background"sv, "foreground"sv }) {
            JsonArray children;
            for (size_t index = 0; index < leaf_count; ++index) {
                auto url_text = MUST(String::formatted("{}{}/scale/{}", prefix, mode, index));
                auto url = parse_url(url_text.bytes_as_string_view());
                children.must_append(bookmark_leaf_json(
                    MUST(String::formatted("harness-bookmark-scale-{}-{}", mode, index)), url,
                    MUST(String::formatted("Scale {} {}", mode, index))));
            }
            imported_folders.must_append(bookmark_folder_json(
                MUST(String::formatted("harness-bookmark-scale-{}", mode)),
                MUST(String::formatted("Harness bookmark scale {}", mode)), move(children)));
        }
        JsonArray lazy_menu_root_children;
        lazy_menu_root_children.must_append(bookmark_leaf_json("harness-lazy-menu-leaf"sv, URL::about_blank(), "Lazy menu leaf"sv));
        JsonArray lazy_menu_child_children;
        lazy_menu_child_children.must_append(bookmark_leaf_json("harness-lazy-menu-nested-leaf"sv, URL::about_blank(), "Lazy nested leaf"sv));
        lazy_menu_root_children.must_append(bookmark_folder_json("harness-lazy-menu-child"sv, "Harness Lazy Nested Folder"sv, move(lazy_menu_child_children)));
        imported_folders.must_append(bookmark_folder_json("harness-lazy-menu-root"sv, "Harness Lazy Menu Root"sv, move(lazy_menu_root_children)));
        // Seed the profile bookmark tree once, as production import does, rather than persisting each fixture item.
        bookmark_store.import_items(imported_folders);

        auto imported_root_id = bookmark_store.root_items().last().id;
        verify_lazy_bookmark_menu_population(window, imported_root_id, "harness-lazy-menu-root"sv, "harness-lazy-menu-child"sv, "harness-lazy-menu-nested-leaf"sv);

        // The 3,000-leaf folders are descendants of the imported root. Building
        // the toolbar must retain only the root shell; opening that root may
        // create folder shells, but must not fan out any leaf QActions.
        auto* imported_root_menu = bookmark_toolbar_menu_for_id(window, imported_root_id);
        VERIFY(imported_root_menu);
        VERIFY(!imported_root_menu->actions().isEmpty());
        auto* background_folder_menu = find_folder_submenu(*imported_root_menu, qstring_from_ak_string("harness-bookmark-scale-background"sv));
        auto* foreground_folder_menu = find_folder_submenu(*imported_root_menu, qstring_from_ak_string("harness-bookmark-scale-foreground"sv));
        VERIFY(background_folder_menu && foreground_folder_menu);
        VERIFY(background_folder_menu->actions().isEmpty());
        VERIFY(foreground_folder_menu->actions().isEmpty());
        imported_root_menu->close();
        QApplication::processEvents();

        auto base_children = model.children(window.m_logical_window_id);
        auto initial_root_count = base_children.size();
        auto original_active = model.active_tab(window.m_logical_window_id);
        auto original_hosts = registry.host_count();
        auto original_live = model.lifecycle_counts().live_tab_count + model.lifecycle_counts().loading_tab_count;
        auto original_dormant = model.lifecycle_counts().dormant_tab_count;
        auto baseline_status = window.statusBar()->currentMessage();
        auto total_tabs_before = window.tab_count();
        auto committed_stacks = Vector<WebView::StackId> {};
        auto operation_started = Clock::now();
        auto profile_import = qEnvironmentVariable("LADYBIRD_BOOKMARK_SCALE_PROFILE") == QStringLiteral("1");

        auto check_folder = [&](StringView mode, size_t expected_hosts, bool foreground) {
            auto stack_name = MUST(String::formatted("Harness bookmark scale {}", mode));
            auto stack = stack_named(model, window.m_logical_window_id, stack_name.bytes_as_string_view());
            VERIFY(stack.has_value());
            committed_stacks.append(stack.value());
            auto children = model.children(window.m_logical_window_id, stack.value());
            VERIFY(children.size() == leaf_count);
            HashTable<WebView::SessionTabId> seen_ids;
            for (size_t index = 0; index < leaf_count; ++index) {
                auto item = children[index];
                VERIFY(item.kind == WebView::ModelItemId::Kind::Tab);
                auto const* record = model.tab(WebView::SessionTabId { item.value });
                VERIFY(record);
                VERIFY(record->parent_stack == stack.value());
                VERIFY(seen_ids.set(record->id) == AK::HashSetResult::InsertedNewEntry);
                auto expected_path = MUST(String::formatted("{}{}/scale/{}", prefix, mode, index));
                VERIFY(record->url.serialize() == expected_path);
                VERIFY(record->title == MUST(String::formatted("Scale {} {}", mode, index)));
                if (foreground && index == 0) {
                    VERIFY(record->lifecycle == WebView::TabLifecycle::Live || record->lifecycle == WebView::TabLifecycle::Loading);
                    VERIFY(model.active_tab(window.m_logical_window_id) == record->id);
                } else {
                    VERIFY(record->lifecycle == WebView::TabLifecycle::Dormant);
                }
            }
            VERIFY(registry.host_count() == expected_hosts);
        };

        auto import_one = [&](StringView mode, WebView::BookmarkFolderStackOpenMode open_mode) {
            double preflush_ms = 0;
            if (profile_import) {
                auto preflush_started = Clock::now();
                window.flush_tab_model_snapshot();
                preflush_ms = std::chrono::duration<double, std::milli>(Clock::now() - preflush_started).count();
            }

            Vector<WebView::TabModelDelta> deltas;
            Optional<Clock::time_point> structural_delta_time;
            auto observer_result = model.add_change_observer([&](auto const& delta) {
                deltas.append(delta);
                if (profile_import && !structural_delta_time.has_value() && (!delta.inserted.is_empty() || !delta.removed.is_empty() || !delta.moved.is_empty()))
                    structural_delta_time = Clock::now();
            });
            VERIFY(!observer_result.is_error());
            auto observer_id = observer_result.release_value();
            ScopeGuard remove_observer = [&] { model.remove_change_observer(observer_id); };
            auto started = Clock::now();
            window.open_bookmark_folder_as_stack(MUST(String::formatted("harness-bookmark-scale-{}", mode)), open_mode);
            auto action_returned = Clock::now();
            auto call_ms = std::chrono::duration<double, std::milli>(action_returned - started).count();
            // Foreground activation can publish separate update-only selection/lifecycle deltas.
            // Emit this receipt before assertions so a failed scale run still says what was observed.
            size_t structural_delta_count = 0;
            size_t update_only_delta_count = 0;
            for (auto const& delta : deltas) {
                bool is_structural = !delta.inserted.is_empty() || !delta.removed.is_empty() || !delta.moved.is_empty();
                if (is_structural)
                    ++structural_delta_count;
                else if (!delta.updated.is_empty())
                    ++update_only_delta_count;
            }
            warnln("METRIC: bookmark_folder_scale_observer mode={} deltas={} structural={} update_only={}", mode, deltas.size(), structural_delta_count, update_only_delta_count);
            VERIFY(structural_delta_count == 1);
            VERIFY(update_only_delta_count <= (open_mode == WebView::BookmarkFolderStackOpenMode::Foreground ? 4u : 0u));
            VERIFY(window.statusBar()->currentMessage() == baseline_status);
            auto expected_host_count = original_hosts + (open_mode == WebView::BookmarkFolderStackOpenMode::Foreground ? 1 : 0);
            check_folder(mode, expected_host_count,
                open_mode == WebView::BookmarkFolderStackOpenMode::Foreground);
            auto inserted_delta = find_if(deltas.begin(), deltas.end(), [](auto const& delta) { return !delta.inserted.is_empty(); });
            VERIFY(inserted_delta != deltas.end());
            VERIFY(inserted_delta->removed.is_empty());
            VERIFY(inserted_delta->moved.is_empty());
            auto expected_insertions = Vector<WebView::ModelItemId> {};
            auto imported_stack = stack_named(model, window.m_logical_window_id, MUST(String::formatted("Harness bookmark scale {}", mode)));
            VERIFY(imported_stack.has_value());
            expected_insertions.append(WebView::ModelItemId::stack(imported_stack.value()));
            auto imported_children = model.children(window.m_logical_window_id, imported_stack.value());
            for (auto item : imported_children)
                expected_insertions.append(item);
            VERIFY(inserted_delta->inserted.size() == expected_insertions.size());
            for (auto expected_item : expected_insertions)
                VERIFY(inserted_delta->inserted.contains([&](auto const& inserted_item) { return inserted_item == expected_item; }));
            for (auto const& delta : deltas) {
                if (&delta == &*inserted_delta)
                    continue;
                VERIFY(delta.inserted.is_empty());
                VERIFY(delta.removed.is_empty());
                VERIFY(delta.moved.is_empty());
                VERIFY(!delta.updated.is_empty());
                if (open_mode == WebView::BookmarkFolderStackOpenMode::Foreground) {
                    auto foreground_leaf = imported_children[0];
                    for (auto updated_item : delta.updated) {
                        VERIFY(updated_item == foreground_leaf || updated_item == WebView::ModelItemId::stack(imported_stack.value()));
                    }
                }
            }
            if (open_mode == WebView::BookmarkFolderStackOpenMode::Background) {
                VERIFY(model.active_tab(window.m_logical_window_id) == original_active);
                VERIFY((model.lifecycle_counts().live_tab_count + model.lifecycle_counts().loading_tab_count) == original_live);
                VERIFY(model.lifecycle_counts().dormant_tab_count == original_dormant + leaf_count);
            } else {
                auto foreground_children = model.children(window.m_logical_window_id, committed_stacks.last());
                auto const* foreground_record = model.tab(WebView::SessionTabId { foreground_children[0].value });
                VERIFY(foreground_record);
                VERIFY(model.active_tab(window.m_logical_window_id) == foreground_record->id);
                VERIFY(registry.host_count() == original_hosts + 1);
            }
            VERIFY(window.tab_count() >= 0);
            VERIFY(static_cast<size_t>(window.tab_count()) == total_tabs_before + (committed_stacks.size() * leaf_count));
            if (profile_import) {
                VERIFY(structural_delta_time.has_value());
                auto action_to_structural_ms = std::chrono::duration<double, std::milli>(structural_delta_time.value() - started).count();
                auto structural_to_return_ms = std::chrono::duration<double, std::milli>(action_returned - structural_delta_time.value()).count();
                outln("METRIC: bookmark_folder_scale_profile mode={} preflush_ms={:.2} action_call_ms={:.2} action_to_structural_ms={:.2} structural_to_return_ms={:.2} model_deltas={} structural_deltas={} update_only_deltas={} hosts_added={} ui_success_or_progress_feedback=none",
                    mode, preflush_ms, call_ms, action_to_structural_ms, structural_to_return_ms, deltas.size(), structural_delta_count, update_only_delta_count, registry.host_count() - original_hosts);
            } else {
                outln("METRIC: bookmark_folder_scale mode={} synchronous_action_commit_publish_ms={:.2} model_deltas={} structural_deltas={} update_only_deltas={} hosts_added={} ui_success_or_progress_feedback=none",
                    mode, call_ms, deltas.size(), structural_delta_count, update_only_delta_count, registry.host_count() - original_hosts);
            }
        };

        import_one("background"sv, WebView::BookmarkFolderStackOpenMode::Background);
        import_one("foreground"sv, WebView::BookmarkFolderStackOpenMode::Foreground);

        VERIFY(model.children(window.m_logical_window_id).size() == initial_root_count + 2);
        VERIFY(model.children(window.m_logical_window_id)[initial_root_count] == WebView::ModelItemId::stack(committed_stacks[0]));
        VERIFY(model.children(window.m_logical_window_id)[initial_root_count + 1] == WebView::ModelItemId::stack(committed_stacks[1]));
        auto final_counts = model.lifecycle_counts();
        VERIFY(final_counts.live_tab_count + final_counts.loading_tab_count == original_live + 1);
        VERIFY(final_counts.dormant_tab_count == original_dormant + (2 * leaf_count) - 1);
        auto active_page = window.current_tab();
        VERIFY(active_page);
        pump_until([&] { return active_page->is_loaded() && !active_page->is_loading(); }, std::chrono::seconds(30));
        auto loaded_ms = std::chrono::duration<double, std::milli>(Clock::now() - operation_started).count();
        VERIFY(registry.host_count() == original_hosts + 1);
        outln("METRIC: bookmark_folder_scale total_import_to_foreground_document_loaded_ms={:.2} hosts_added=1; event-loop completion, not display FPS",
            loaded_ms);
    }

    static void verify_scheduler_and_snapshot_costs(BrowserWindow& window)
    {
        auto& model = window.session().tab_model();
        auto& registry = window.session().tab_host_registry();
        auto settings = Application::settings().tab_settings();
        auto original = settings;
        settings.automatic_hibernation_enabled = true;
        settings.automatic_hibernation_timeout_minutes = 1;
        Application::settings().set_tab_settings(settings);
        auto hosts_before = registry.host_count();
        auto dormant_before = model.lifecycle_counts().dormant_tab_count;
        Vector<double> scheduler_samples;
        for (size_t i = 0; i < 20; ++i) {
            auto start = Clock::now();
            window.run_automatic_hibernation();
            scheduler_samples.append(std::chrono::duration<double, std::milli>(Clock::now() - start).count());
        }
        // The scheduler never visits dormant records, so it cannot wake or create a page for them.
        VERIFY(registry.host_count() <= hosts_before);
        VERIFY(model.lifecycle_counts().dormant_tab_count == dormant_before);
        VERIFY(model.lifecycle_counts().loading_tab_count == 0 || registry.host_count() <= hosts_before);
        Application::settings().set_tab_settings(original);
        report_percentiles("automatic hibernation pass over a 4,000+ record window"sv, scheduler_samples, 16.7, {});

        Vector<double> flush_samples;
        for (size_t i = 0; i < 10; ++i) {
            window.persist_tab_model_snapshot();
            auto start = Clock::now();
            window.flush_tab_model_snapshot();
            flush_samples.append(std::chrono::duration<double, std::milli>(Clock::now() - start).count());
        }
        // NB: Reported, not gated: this is the coalesced topology write, which runs at most once per 250 ms.
        report_percentiles("coalesced topology snapshot write"sv, flush_samples, 1000.0, {});
        outln("PASS: automatic hibernation over {} logical tabs created no hosts and woke no dormant records.", window.tab_count());
    }

    static Vector<double> measure_scroll_repaint(TabStripView& view, TabStripView::Axis axis, size_t count, Tab* require_loading = nullptr)
    {
        Vector<double> samples;
        samples.ensure_capacity(count);
        view.ensurePolished();
        QApplication::processEvents();
        for (size_t i = 0; i < 5; ++i) {
            scroll_to_sample(view, axis, i);
            paint_offscreen(view);
        }
        for (size_t i = 0; i < count; ++i) {
            if (i % 15 == 0)
                log_harness_iteration("scroll/repaint", i);
            if (require_loading && !require_loading->is_loading())
                break;
            auto start = Clock::now();
            auto scroll_start = Clock::now();
            scroll_to_sample(view, axis, i + 5);
            auto scroll_ms = std::chrono::duration<double, std::milli>(Clock::now() - scroll_start).count();
            auto paint_start = Clock::now();
            paint_offscreen(view);
            auto paint_ms = std::chrono::duration<double, std::milli>(Clock::now() - paint_start).count();
            auto event_start = Clock::now();
            QApplication::processEvents();
            auto event_ms = std::chrono::duration<double, std::milli>(Clock::now() - event_start).count();
            auto elapsed_ms = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
            samples.append(elapsed_ms);
            if (elapsed_ms > 33.3) {
                auto* bar = axis == TabStripView::Axis::Horizontal ? view.horizontalScrollBar() : view.verticalScrollBar();
                std::fprintf(stderr, "[tabs-harness] slow scroll/repaint sample axis=%s iteration=%zu elapsed=%.2fms scroll=%.2fms paint=%.2fms process_events=%.2fms projection=%zu range=%d painted=%zu\n",
                    axis == TabStripView::Axis::Horizontal ? "horizontal" : "vertical", i, elapsed_ms, scroll_ms, paint_ms, event_ms,
                    view.projection_count(), bar->maximum(), view.last_painted_count());
                std::fflush(stderr);
            }
            auto visible = view.visible_range();
            VERIFY(view.last_painted_count() <= visible.end - visible.first + 2);
        }
        return samples;
    }

    static Optional<u64> process_rss_kib(int process_id)
    {
#if defined(AK_OS_LINUX)
        auto path = process_id == 0 ? std::string("/proc/self/status") : std::string("/proc/") + std::to_string(process_id) + "/status";
        std::ifstream status(path);
        std::string line;
        while (std::getline(status, line)) {
            if (!line.starts_with("VmRSS:"))
                continue;
            std::istringstream fields(line.substr(6));
            unsigned long long value = 0;
            if (fields >> value)
                return static_cast<u64>(value);
            return {};
        }
#else
        (void)process_id;
#endif
        return {};
    }

    static int active_web_content_pid(BrowserWindow& window)
    {
        auto active_id = window.session().tab_model().active_tab(window.m_logical_window_id);
        VERIFY(active_id.has_value());
        auto* host = window.session().tab_host_registry().host(active_id.value());
        VERIFY(host);
        auto* view = host->view_implementation();
        VERIFY(view);
        auto pid = view->page().client().pid();
        VERIFY(pid > 0);
        return static_cast<int>(pid);
    }

    static void verify_presentation_performance_only(BrowserWindow& window)
    {
        auto& model = window.session().tab_model();
        auto& registry = window.session().tab_host_registry();
        VERIFY(window.tab_count() == 3000);
        VERIFY(window.m_tabs_container->count() == 3000);
        VERIFY(window.m_tabs_container->live_host_count() == 1);
        VERIFY(registry.host_count() == 1);
        VERIFY(model.lifecycle_counts().logical_tab_count == 3000);
        VERIFY(model.lifecycle_counts().dormant_tab_count == 2999);
        wait_for_live_pages_to_settle(window);

        auto stack_id = first_stack(model, window.m_logical_window_id);
        if (!stack_id.has_value()) {
            Vector<WebView::SessionTabId> dormant_tabs;
            for (auto item : model.children(window.m_logical_window_id)) {
                if (item.kind != WebView::ModelItemId::Kind::Tab)
                    continue;
                auto const* record = model.tab(item.value);
                if (!record || record->pinned || record->lifecycle != WebView::TabLifecycle::Dormant)
                    continue;
                dormant_tabs.append(record->id);
                if (dormant_tabs.size() == 2)
                    break;
            }
            VERIFY(dormant_tabs.size() == 2);
            auto created = window.create_stack_from_tabs(move(dormant_tabs), "Performance fixture stack"_string);
            VERIFY(!created.is_error());
            stack_id = created.release_value();
        }
        VERIFY(stack_id.has_value());

        auto stack_leaf = first_leaf(model, stack_id.value());
        VERIFY(stack_leaf.has_value());
        auto stack_descendants = model.descendant_count(stack_id.value());
        if (qEnvironmentVariable("LADYBIRD_TAB_PERFORMANCE_SEED") == QStringLiteral("stack"))
            VERIFY(stack_descendants >= 1000);

        window.m_tabs_container->set_mode(TabStackStrip::Mode::Horizontal);
        auto& strip = window.m_tabs_container->tab_strip();
        strip.set_stack_presentation(TabStackStrip::StackPresentation::TwoLevel);
        strip.set_current_tab(stack_leaf.value());
        QApplication::processEvents();
        VERIFY(strip.secondary_strip().isVisible());
        auto secondary_projection_count = strip.secondary_strip().projection_count();
        VERIFY(secondary_projection_count > 0);
        outln("METRIC: tab_presentation_selected_stack_leaf={} stack_descendants={} secondary_projection_count={}",
            stack_leaf.value(), stack_descendants, secondary_projection_count);

        auto* active_tab = window.current_tab();
        VERIFY(active_tab);
        auto active_id = model.active_tab(window.m_logical_window_id);
        VERIFY(active_id.has_value());
        VERIFY(window.m_tabs_container->current_tab_id() == active_id);
        auto initial_rss = process_rss_kib(0);
        auto child_pid = active_web_content_pid(window);
        auto initial_child_rss = process_rss_kib(child_pid);

        auto import_prefix = qEnvironmentVariable("LADYBIRD_TAB_IMPORT_URL_PREFIX");
        VERIFY(!import_prefix.isEmpty());
        auto loading_url_bytes = (import_prefix + QStringLiteral("snapshot-success")).toUtf8();
        auto loading_url = URL::Parser::basic_parse(StringView { loading_url_bytes.constData(), static_cast<size_t>(loading_url_bytes.size()) });
        VERIFY(loading_url.has_value());
        VERIFY(window.current_tab() == active_tab);
        VERIFY(model.active_tab(window.m_logical_window_id) == active_id);
        VERIFY(window.m_tabs_container->current_tab_id() == active_id);
        active_tab->navigate(loading_url.value());
        pump_until([&] { return active_tab->is_loading(); }, std::chrono::seconds(5));
        auto loading_scroll = measure_scroll_repaint(window.m_tabs_container->tab_strip().primary_strip(), TabStripView::Axis::Horizontal, 30, active_tab);
        outln("METRIC: tab_presentation_loading samples={} expected=30 endpoint=snapshot-success", loading_scroll.size());
        VERIFY(loading_scroll.size() == 30);
        report_percentiles("horizontal scroll/repaint during selected-page load"sv, loading_scroll, 16.7, 33.3);
        pump_until([&] { return !active_tab->is_loading() && active_tab->is_loaded() && active_tab->url() == loading_url.value(); }, std::chrono::seconds(15));
        VERIFY(window.current_tab() == active_tab);
        VERIFY(model.active_tab(window.m_logical_window_id) == active_id);

        strip.set_mode(TabStackStrip::Mode::Horizontal);
        auto primary_scroll = measure_scroll_repaint(strip.primary_strip(), TabStripView::Axis::Horizontal, 60);
        auto secondary_scroll = measure_scroll_repaint(strip.secondary_strip(), TabStripView::Axis::Horizontal, 60);
        window.m_tabs_container->set_mode(TabStackStrip::Mode::Vertical);
        // The vertical tree's normal default is collapsed. Expand its projection for this
        // presentation-only measurement so it covers the same large stack data as the
        // accordion/popup samples; this does not activate or materialize any tab.
        strip.primary_strip().set_projection(TabStripView::Axis::Vertical, {}, true);
        QApplication::processEvents();
        auto vertical_projection_count = strip.primary_strip().projection_count();
        VERIFY(vertical_projection_count >= stack_descendants);
        VERIFY(strip.primary_strip().visible_range().end > strip.primary_strip().visible_range().first);
        outln("METRIC: tab_presentation_vertical_expanded projection_count={} stack_descendants={} populated_samples=60",
            vertical_projection_count, stack_descendants);
        auto vertical_scroll = measure_scroll_repaint(strip.primary_strip(), TabStripView::Axis::Vertical, 60);
        window.m_tabs_container->set_mode(TabStackStrip::Mode::Horizontal);
        QApplication::processEvents();
        auto collapse_times = measure_collapse_expand(window, stack_id.value(), 30);
        measure_dismiss_menus(window, stack_id.value(), 30);
        auto presentation_samples = measure_stack_presentations(window, stack_id.value());

        VERIFY(window.tab_count() == 3000);
        VERIFY(window.m_tabs_container->count() == 3000);
        VERIFY(window.m_tabs_container->live_host_count() == 1);
        VERIFY(registry.host_count() == 1);
        VERIFY(model.lifecycle_counts().logical_tab_count == 3000);
        VERIFY(model.lifecycle_counts().dormant_tab_count == 2999);

        report_percentiles("horizontal root strip scroll/repaint"sv, primary_scroll, 16.7, 33.3);
        report_percentiles("horizontal secondary stack scroll/repaint"sv, secondary_scroll, 16.7, 33.3);
        report_percentiles("vertical tree scroll/repaint"sv, vertical_scroll, 16.7, 33.3);
        report_percentiles("stack collapse/expand"sv, collapse_times, 100.0, {});
        report_percentiles("accordion root strip scroll/repaint"sv, presentation_samples.accordion, 16.7, 33.3);
        report_percentiles("compact root strip scroll/repaint"sv, presentation_samples.compact, 16.7, 33.3);
        report_percentiles("compact stack popup list scroll/repaint"sv, presentation_samples.popup, 16.7, 33.3);
        report_percentiles("compact stack popup open"sv, presentation_samples.popup_open, 100.0, {});

        auto final_rss = process_rss_kib(0);
        auto final_child_rss = process_rss_kib(child_pid);
        outln("METRIC: tab_presentation_rss seed={} self_kib={}->{} owned_webcontent_pid={} owned_webcontent_kib={}->{} (Linux VmRSS; excludes GPU and other helpers)",
            qEnvironmentVariable("LADYBIRD_TAB_PERFORMANCE_SEED").toUtf8().constData(),
            initial_rss.has_value() ? String::number(initial_rss.value()) : "unavailable"_string,
            final_rss.has_value() ? String::number(final_rss.value()) : "unavailable"_string,
            child_pid,
            initial_child_rss.has_value() ? String::number(initial_child_rss.value()) : "unavailable"_string,
            final_child_rss.has_value() ? String::number(final_child_rss.value()) : "unavailable"_string);
    }

    static void scroll_to_sample(TabStripView& view, TabStripView::Axis axis, size_t sample)
    {
        auto* bar = axis == TabStripView::Axis::Horizontal ? view.horizontalScrollBar() : view.verticalScrollBar();
        auto range = max(bar->maximum(), 1);
        bar->setValue(static_cast<int>((sample * 137) % static_cast<size_t>(range + 1)));
    }

    static void paint_offscreen(QWidget& widget)
    {
        widget.repaint();
        QImage image(max(widget.width(), 1), max(widget.height(), 1), QImage::Format_ARGB32_Premultiplied);
        QPainter painter(&image);
        widget.render(&painter);
        painter.end();
    }

    static void report_projection(StringView label, TabStripView& view, TabStripView::Axis axis)
    {
        auto* bar = axis == TabStripView::Axis::Horizontal ? view.horizontalScrollBar() : view.verticalScrollBar();
        outln("{}: projection_count={} scroll_range={} visible_rows={}", label, view.projection_count(), bar->maximum(), view.visible_range().end - view.visible_range().first);
    }

    static double percentile(Vector<double> const& samples, double fraction)
    {
        VERIFY(!samples.is_empty());
        Vector<double> sorted = samples;
        quick_sort(sorted);
        auto index = static_cast<size_t>(ceil(fraction * static_cast<double>(sorted.size()))) - 1;
        return sorted[min(index, sorted.size() - 1)];
    }

    static void report_percentiles(StringView label, Vector<double> const& samples, double p95_limit, Optional<double> p99_limit)
    {
        auto p50 = percentile(samples, 0.50);
        auto p95 = percentile(samples, 0.95);
        auto p99 = percentile(samples, 0.99);
        std::fprintf(stderr, "[tabs-harness] percentile label=%.*s n=%zu p50=%.2fms p95=%.2fms limit=%.2fms p99=%.2fms p99_limit=",
            static_cast<int>(label.length()), label.characters_without_null_termination(), samples.size(), p50, p95, p95_limit, p99);
        if (p99_limit.has_value())
            std::fprintf(stderr, "%.2fms\n", p99_limit.value());
        else
            std::fprintf(stderr, "none\n");
        std::fflush(stderr);
        VERIFY(p95 <= p95_limit);
        if (p99_limit.has_value())
            VERIFY(p99 <= p99_limit.value());
    }

    static QAction* action_named(QMenu& menu, QString const& label)
    {
        for (auto* action : menu.actions()) {
            if (action->text() == label)
                return action;
        }
        return nullptr;
    }

    static QMenu* submenu_named(QMenu& menu, QString const& title)
    {
        for (auto* action : menu.actions()) {
            auto* submenu = action->menu();
            if (!submenu)
                continue;
            if (submenu->title() == title)
                return submenu;
            if (auto* nested = submenu_named(*submenu, title))
                return nested;
        }
        return nullptr;
    }

    static QMenu* menu_bar_submenu_named(QMenuBar& menu_bar, QString const& title)
    {
        for (auto* action : menu_bar.actions()) {
            auto* menu = action->menu();
            if (!menu)
                continue;
            if (menu->title().remove('&') == title)
                return menu;
            if (auto* nested = submenu_named(*menu, title))
                return nested;
        }
        return nullptr;
    }

    static void refresh_menu(QMenu& menu)
    {
        menu.popup(QPoint { 40, 40 });
        QApplication::processEvents();
        menu.close();
        QApplication::processEvents();
    }

    static bool menu_has_action(QMenu const& menu, QString const& label)
    {
        for (auto* action : menu.actions()) {
            if (action->text() == label)
                return true;
            if (auto* submenu = action->menu(); submenu && menu_has_action(*submenu, label))
                return true;
        }
        return false;
    }

    static void install_value_inspector_fixture(WebView::BrowsingSession& session, StringView value_key, StringView serialized_value)
    {
        static constexpr auto installation_id = "customization-private-values-isolation"sv;
        auto* manager = MUST(session.ensure_customization_manager(WebView::Application::profile().paths().data));
        VERIFY(!MUST(manager->active(installation_id)).has_value());

        auto installation = WebView::Customization::Installation {
            .id = MUST(String::from_utf8(installation_id)),
            .kind = WebView::Customization::Kind::Script,
            .name = "Stored values session fixture"_string,
            .version = "1"_string,
            .source = "// ==UserScript==\n// @name Stored values session fixture\n// @namespace browser-window-test\n// @version 1\n// @grant none\n// ==/UserScript==\n"_string,
            .provenance_json = "{}"_string,
            .grants = {},
            .dependencies = {},
            .order = 0,
            .enabled = true,
            .has_local_edits = false,
        };
        auto review = MUST(manager->stage_import(installation));
        MUST(manager->promote(review.review_key, review.added_grants, false));
        MUST(manager->store().set_value(installation_id, value_key, serialized_value));
    }

    static void verify_value_inspector_session(Tab& tab, bool is_private)
    {
        JsonObject configuration;
        configuration.set("id"sv, "customization-private-values-isolation"sv);
        configuration.set("mode"sv, is_private ? "private"sv : "normal"sv);
        configuration.set("ownKey"sv, is_private ? "private-only"sv : "normal-only"sv);
        configuration.set("forbiddenKey"sv, is_private ? "normal-only"sv : "private-only"sv);
        configuration.set("ownValue"sv, is_private ? "private-session-value"sv : "normal-session-value"sv);

        StringBuilder script;
        script.append(R"JS((() => {
            const configuration = )JS"sv);
        auto serialized_configuration = configuration.serialized();
        script.append(serialized_configuration);
        script.append(R"JS(;
            document.title = `stored-values-${configuration.mode}-started`;
            let sequence = 0;
            const request = (name, payload, responseName) => new Promise(resolve => {
                const requestId = `stored-inspector-${configuration.mode}-${++sequence}`;
                const timeout = setTimeout(() => {
                    document.removeEventListener("WebUIMessage", onMessage);
                    resolve({ success: false, timedOut: true });
                }, 5000);
                const onMessage = event => {
                    if (event.detail?.name !== responseName || event.detail.data?.requestId !== requestId)
                        return;
                    clearTimeout(timeout);
                    document.removeEventListener("WebUIMessage", onMessage);
                    resolve(event.detail.data);
                };
                document.addEventListener("WebUIMessage", onMessage);
                ladybird.sendMessage(name, { requestId, ...payload });
            });
            (async () => {
                const keyPage = await request("listCustomizationValueKeys", { id: configuration.id, offset: 0, limit: 10 }, "customizationValueKeysListed");
                document.title = `stored-values-${configuration.mode}-progress-1-${keyPage.success ? 1 : 0}${keyPage.timedOut ? 1 : 0}`;
                const ownValue = await request("revealCustomizationValue", { id: configuration.id, key: configuration.ownKey }, "customizationValueRevealed");
                document.title = `stored-values-${configuration.mode}-progress-2-${ownValue.success ? 1 : 0}${ownValue.timedOut ? 1 : 0}`;
                const forbiddenValue = await request("revealCustomizationValue", { id: configuration.id, key: configuration.forbiddenKey }, "customizationValueRevealed");
                document.title = `stored-values-${configuration.mode}-progress-3-${forbiddenValue.success ? 1 : 0}${forbiddenValue.timedOut ? 1 : 0}`;
                let decodedOwnValueMatches = false;
                try {
                    decodedOwnValueMatches = ownValue.success && JSON.parse(ownValue.value) === configuration.ownValue;
                } catch { }
                const hasOwnKey = keyPage.success && keyPage.keys.includes(configuration.ownKey);
                const excludesForeignKey = keyPage.success && !keyPage.keys.includes(configuration.forbiddenKey);
                const ownRevealSucceeded = ownValue.success;
                const foreignRevealDenied = !forbiddenValue.success;
                const passed = keyPage.success
                    && hasOwnKey
                    && excludesForeignKey
                    && decodedOwnValueMatches
                    && foreignRevealDenied;
                document.title = `stored-values-${configuration.mode}-result-${keyPage.success ? 1 : 0}${hasOwnKey ? 1 : 0}${excludesForeignKey ? 1 : 0}${ownRevealSucceeded ? 1 : 0}${decodedOwnValueMatches ? 1 : 0}${foreignRevealDenied ? 1 : 0}`;
            })().catch(() => {
                document.title = `stored-values-${configuration.mode}-result-error`;
            });
        })();)JS"sv);
        tab.view().run_javascript(MUST(script.to_string()));

        auto mode_name = is_private ? "private"sv : "normal"sv;
        auto result_prefix = MUST(String::formatted("stored-values-{}-result-", mode_name));
        auto expected_title = is_private ? QStringLiteral("stored-values-private-result-111111") : QStringLiteral("stored-values-normal-result-111111");
        // The progress titles are deliberately nonterminal: each request is awaited
        // in sequence, so returning on progress would abort before the next response.
        pump_until([&] { return tab.title().startsWith(qstring_from_ak_string(result_prefix)); }, std::chrono::seconds(20));
        VERIFY(tab.title() == expected_title);
    }

    static void verify_customization_menu(BrowserWindow& window)
    {
        auto* edit_menu = menu_bar_submenu_named(*window.menuBar(), "Edit");
        VERIFY(edit_menu);
        auto* menu_bar_action = action_named(*edit_menu, "Customizations...");
        VERIFY(menu_bar_action);

        auto* compact_menu = window.findChild<QMenu*>("LadybirdMenu");
        VERIFY(compact_menu);
        auto* compact_action = action_named(*compact_menu, "Customizations...");
        VERIFY(compact_action);
        VERIFY(menu_bar_action == compact_action);

        auto existing_tab_count = window.tab_count();
        compact_action->trigger();
        auto* tab = window.current_tab();
        VERIFY(window.tab_count() == existing_tab_count + 1);
        VERIFY(tab);
        QEventLoop wait_for_navigation;
        QTimer poll_navigation;
        poll_navigation.setInterval(10);
        QObject::connect(&poll_navigation, &QTimer::timeout, &wait_for_navigation, [&] {
            if (tab->is_loaded() && tab->view().url().serialize() == "about:customization"sv)
                wait_for_navigation.quit();
        });
        QTimer::singleShot(10'000, &wait_for_navigation, &QEventLoop::quit);
        poll_navigation.start();
        if (!tab->is_loaded() || tab->view().url().serialize() != "about:customization"sv)
            wait_for_navigation.exec();
        poll_navigation.stop();
        VERIFY(tab->is_loaded());
        VERIFY(tab->view().url().serialize() == "about:customization"sv);
        VERIFY(&tab->view().session() == &window.session());
    }

    static void verify_site_customization(BrowserWindow& window)
    {
        auto& session = window.session();
        auto* manager = MUST(session.ensure_customization_manager(WebView::Application::profile().paths().data));
        static constexpr auto script_id = "site-override-script-fixture"sv;
        static constexpr auto style_id = "site-override-style-fixture"sv;
        VERIFY(!MUST(manager->active(script_id)).has_value());
        VERIFY(!MUST(manager->active(style_id)).has_value());

        auto import_prefix_bytes = qEnvironmentVariable("LADYBIRD_TAB_IMPORT_URL_PREFIX").toUtf8();
        auto import_prefix = MUST(String::from_utf8(StringView { import_prefix_bytes.constData(), static_cast<size_t>(import_prefix_bytes.size()) }));
        auto import_base = parse_url(import_prefix.bytes_as_string_view());
        auto port = import_base.port_or_default();
        auto localhost_url_text = MUST(String::formatted("http://localhost:{}/site-customization/page", port));
        auto ipv4_url_text = MUST(String::formatted("http://127.0.0.1:{}/site-customization/page", port));
        auto localhost_url = parse_url(localhost_url_text.bytes_as_string_view());
        auto ipv4_url = parse_url(ipv4_url_text.bytes_as_string_view());

        auto script_source = R"JS(// ==UserScript==
// @name Site override fixture
// @namespace browser-window-test
// @version 1
// @match http://127.0.0.1/*
// @match http://localhost/*
// @run-at document-start
// @grant GM.registerMenuCommand
// ==/UserScript==
document.addEventListener("DOMContentLoaded", () => { document.documentElement.dataset.siteOverrideScript = location.hostname; }, { once: true });
GM.registerMenuCommand("Site policy probe", () => { document.title = "site-token-still-live"; });
)JS"_string;
        auto style_source = MUST(String::formatted(
            "/* ==UserStyle==\n"
            "@name Site override style fixture\n"
            "@namespace browser-window-test\n"
            "@version 1\n"
            "==/UserStyle== */\n"
            "@-moz-document url-prefix(\"http://127.0.0.1:{}\"), url-prefix(\"http://localhost:{}\") {{\n"
            "#site-probe {{ color: rgb(0, 128, 0) !important; }}\n"
            "}}\n",
            port, port));
        auto install = [&](StringView id, WebView::Customization::Kind kind, String name, String source) {
            WebView::Customization::Installation installation {
                .id = MUST(String::from_utf8(id)),
                .kind = kind,
                .name = move(name),
                .version = "1"_string,
                .source = move(source),
                .provenance_json = "{}"_string,
                .grants = {},
                .dependencies = {},
                .order = 0,
                .enabled = true,
                .has_local_edits = false,
            };
            auto review = MUST(manager->stage_import(installation));
            MUST(manager->promote(review.review_key, review.added_grants, false));
        };
        install(script_id, WebView::Customization::Kind::Script, "Site override fixture script"_string, move(script_source));
        install(style_id, WebView::Customization::Kind::Style, "Site override fixture style"_string, move(style_source));

        auto wait_for_page = [&](Tab& tab, StringView host, bool script_ran, StringView expected_color) {
            auto expected = MUST(String::formatted("site-ready:{}:{}:{}", host, script_ran ? "ran"sv : "absent"sv, expected_color));
            pump_until([&] { return tab.is_loaded() && !tab.is_loading() && tab.title() == qstring_from_ak_string(expected); }, std::chrono::seconds(20));
        };
        auto* ipv4_tab = window.current_tab();
        VERIFY(ipv4_tab);
        ipv4_tab->navigate(ipv4_url);
        wait_for_page(*ipv4_tab, "127.0.0.1"sv, true, "rgb(0, 128, 0)"sv);
        auto& localhost_tab = window.new_tab_from_url(localhost_url, Web::HTML::ActivateTab::Yes, BrowserWindow::TabLocation::end());
        wait_for_page(localhost_tab, "localhost"sv, true, "rgb(0, 128, 0)"sv);

        auto customization_url = URL::Parser::basic_parse("about:customization"sv);
        VERIFY(customization_url.has_value());
        auto& manager_tab = window.new_tab_from_url(customization_url.release_value(), Web::HTML::ActivateTab::Yes, BrowserWindow::TabLocation::end());
        pump_until([&] { return manager_tab.is_loaded() && !manager_tab.is_loading() && manager_tab.view().url().serialize() == "about:customization"sv; }, std::chrono::seconds(20));

        auto mutate_site_override_through_ui = [&](StringView installation_id, StringView filter, StringView host_url, StringView host, bool disabled) {
            JsonObject configuration;
            configuration.set("id"sv, installation_id);
            configuration.set("filter"sv, filter);
            configuration.set("url"sv, host_url);
            configuration.set("host"sv, host);
            configuration.set("disabled"sv, disabled);
            auto serialized = configuration.serialized();
            StringBuilder script;
            script.append(R"JS((() => {
                const configuration = )JS"sv);
            script.append(serialized);
            script.append(R"JS(;
                const finish = suffix => { document.title = `site-control:${configuration.id}:${suffix}`; };
                const deadline = Date.now() + 15000;
                const poll = () => {
                    const tab = document.querySelector(configuration.filter === 'style' ? '#tab-style' : '#tab-script');
                    if (tab && tab.getAttribute('aria-selected') !== 'true') tab.click();
                    const row = [...document.querySelectorAll('#customization-list .list-row')]
                        .find(candidate => candidate.dataset.installationId === configuration.id);
                    if (tab?.getAttribute('aria-selected') === 'true' && row) {
                        row.querySelector('.item-select')?.click();
                        const ready = () => {
                            const panel = document.querySelector('#site-overrides-panel');
                            if (!panel || panel.hidden || document.querySelector('#add-site-override')?.disabled) {
                                if (Date.now() >= deadline) return finish('error-panel');
                                return setTimeout(ready, 20);
                            }
                            if (configuration.disabled) {
                                const input = document.querySelector('#site-override-url');
                                input.value = configuration.url;
                                document.querySelector('#add-site-override').click();
                            } else {
                                const item = [...document.querySelectorAll('#site-override-list li')]
                                    .find(candidate => candidate.textContent.includes(configuration.host));
                                const button = item?.querySelector('button');
                                if (!button) return finish('error-missing-host');
                                button.click();
                            }
                            const applied = () => {
                                const present = [...document.querySelectorAll('#site-override-list li')]
                                    .some(candidate => candidate.textContent.includes(configuration.host));
                                if (present === configuration.disabled && document.querySelector('#global-status')?.dataset.error !== 'true')
                                    return finish('saved');
                                if (Date.now() >= deadline) return finish('error-apply');
                                setTimeout(applied, 20);
                            };
                            applied();
                        };
                        return ready();
                    }
                    if (Date.now() >= deadline) return finish('error-item');
                    setTimeout(poll, 20);
                };
                poll();
            })();)JS"sv);
            manager_tab.view().run_javascript(MUST(script.to_string()));
            auto expected_title = qstring_from_ak_string(MUST(String::formatted("site-control:{}:saved", installation_id)));
            auto prefix = qstring_from_ak_string(MUST(String::formatted("site-control:{}:", installation_id)));
            pump_until([&] { return manager_tab.title().startsWith(prefix); }, std::chrono::seconds(20));
            VERIFY(manager_tab.title() == expected_title);
        };

        mutate_site_override_through_ui(style_id, "style"sv, localhost_url_text.bytes_as_string_view(), "localhost"sv, true);
        auto await_color = [&](Tab& tab, StringView color, StringView result_title) {
            StringBuilder script;
            script.append(R"JS((() => {
                const expected = )JS"sv);
            script.append(JsonValue { color }.serialized());
            script.append(R"JS(;
                const title = )JS"sv);
            script.append(JsonValue { result_title }.serialized());
            script.append(R"JS(;
                const deadline = Date.now() + 10000;
                const poll = () => {
                    const element = document.querySelector('#site-probe');
                    if (element && getComputedStyle(element).color === expected) { document.title = title; return; }
                    if (Date.now() < deadline) setTimeout(poll, 20);
                };
                poll();
            })();)JS"sv);
            tab.view().run_javascript(MUST(script.to_string()));
            auto expected = qstring_from_ak_string(MUST(String::from_utf8(result_title)));
            pump_until([&] { return tab.title() == expected; }, std::chrono::seconds(12));
        };
        await_color(*ipv4_tab, "rgb(0, 128, 0)"sv, "site-style-ipv4-retained"sv);
        await_color(localhost_tab, "rgb(0, 0, 0)"sv, "site-style-localhost-live-excluded"sv);

        auto& runtime = manager->runtime(session);
        Vector<WebView::Customization::MenuCommandInfo> ipv4_commands;
        pump_until([&] {
            ipv4_commands = runtime.menu_commands_for_page(ipv4_tab->view().page());
            return ipv4_commands.size() == 1;
        }, std::chrono::seconds(10));
        VERIFY(ipv4_commands[0].installation_id == script_id);
        MUST(runtime.invoke_menu_command(ipv4_commands[0].token, ipv4_commands[0].command_id));
        pump_until([&] { return ipv4_tab->title() == QStringLiteral("site-token-still-live"); }, std::chrono::seconds(10));

        mutate_site_override_through_ui(script_id, "script"sv, localhost_url_text.bytes_as_string_view(), "localhost"sv, true);
        localhost_tab.navigate(localhost_url);
        wait_for_page(localhost_tab, "localhost"sv, false, "rgb(0, 0, 0)"sv);
        ipv4_tab->navigate(ipv4_url);
        wait_for_page(*ipv4_tab, "127.0.0.1"sv, true, "rgb(0, 128, 0)"sv);

        mutate_site_override_through_ui(style_id, "style"sv, localhost_url_text.bytes_as_string_view(), "localhost"sv, false);
        await_color(localhost_tab, "rgb(0, 128, 0)"sv, "site-style-localhost-live-restored"sv);
        VERIFY(window.tab_count() >= 3);
    }

    static void verify_gm_menu_commands(BrowserWindow& window, StringView session_label)
    {
        auto* manager = MUST(window.session().ensure_customization_manager(WebView::Application::profile().paths().data));
        auto install_command_script = [&](StringView suffix) {
            auto fixture_name = MUST(String::formatted("{} {} menu fixture script", session_label, suffix));
            auto command_name = MUST(String::formatted("{} {} command", session_label, suffix));
            auto result_title = MUST(String::formatted("{}-{}-menu-command-ran", session_label, suffix));
            // Reuse the same two logical IDs in the normal and private stores so menu
            // enumeration must remain bound to the owning session.
            auto installation_id = MUST(String::formatted("{}-session-menu-command-fixture", suffix));
            auto source = MUST(String::formatted(
                "// ==UserScript==\n"
                "// @name {}\n"
                "// @namespace browser-window-test\n"
                "// @version 1\n"
                "// @match http://127.0.0.1/*\n"
                "// @grant GM.registerMenuCommand\n"
                "// @run-at document-start\n"
                "// ==/UserScript==\n"
                "GM.registerMenuCommand(\"{}\", () => {{ document.title = \"{}\"; }});\n",
                fixture_name, command_name, result_title));
            VERIFY(!MUST(manager->active(installation_id)).has_value());
            WebView::Customization::Installation installation {
                .id = installation_id,
                .kind = WebView::Customization::Kind::Script,
                .name = fixture_name,
                .version = "1"_string,
                .source = source,
                .provenance_json = "{}"_string,
                .grants = { "GM.registerMenuCommand"_string },
                .dependencies = {},
                .order = 0,
                .enabled = true,
                .has_local_edits = false,
            };
            auto review = MUST(manager->stage_import(installation));
            MUST(manager->promote(review.review_key, review.added_grants, false));
        };
        install_command_script("a"sv);
        install_command_script("z"sv);

        auto import_prefix_bytes = qEnvironmentVariable("LADYBIRD_TAB_IMPORT_URL_PREFIX").toUtf8();
        auto import_prefix = MUST(String::from_utf8(StringView { import_prefix_bytes.constData(), static_cast<size_t>(import_prefix_bytes.size()) }));
        auto target = MUST(String::formatted("{}foreground/gm-menu-command-{}", import_prefix, session_label));
        auto target_url = URL::Parser::basic_parse(target);
        VERIFY(target_url.has_value());
        auto* tab = window.current_tab();
        VERIFY(tab);
        tab->navigate(target_url.release_value());
        pump_until([&] { return tab->is_loaded() && !tab->is_loading() && tab->view().url().serialize() == target; }, std::chrono::seconds(20));

        auto& runtime = manager->runtime(window.session());
        pump_until([&] { return runtime.menu_commands_for_page(tab->view().page()).size() == 2; }, std::chrono::seconds(15));
        auto* menu = window.findChild<QMenu*>("UserScriptCommandsMenu");
        VERIFY(menu);
        refresh_menu(*menu);
        auto other_session = session_label == "normal"sv ? "private"sv : "normal"sv;
        Vector<QAction*> command_actions;
        for (auto* action : menu->actions()) {
            if (!action->isEnabled())
                continue;
            command_actions.append(action);
            VERIFY(!action->text().startsWith(qstring_from_ak_string(other_session)));
        }
        VERIFY(command_actions.size() == 2u);
        auto expected_a_label = MUST(String::formatted("{} a menu fixture script: {} a command", session_label, session_label));
        auto expected_z_label = MUST(String::formatted("{} z menu fixture script: {} z command", session_label, session_label));
        VERIFY(command_actions[0]->text() == qstring_from_ak_string(expected_a_label));
        VERIFY(command_actions[1]->text() == qstring_from_ak_string(expected_z_label));
        auto* stale_command_action = command_actions[0];
        command_actions[0]->trigger();
        pump_until([&] { return tab->title() == qstring_from_ak_string(MUST(String::formatted("{}-a-menu-command-ran", session_label))); }, std::chrono::seconds(10));
        command_actions[1]->trigger();
        pump_until([&] { return tab->title() == qstring_from_ak_string(MUST(String::formatted("{}-z-menu-command-ran", session_label))); }, std::chrono::seconds(10));

        // Keep the already-rendered QAction, then navigate away. Triggering that stale chrome
        // item must not run the old script in the new document.
        tab->navigate(URL::about_blank());
        pump_until([&] { return tab->is_loaded() && !tab->is_loading() && tab->view().url().serialize() == "about:blank"sv; }, std::chrono::seconds(15));
        auto title_after_navigation = tab->title();
        stale_command_action->trigger();
        pump_for(std::chrono::milliseconds(100));
        VERIFY(tab->title() == title_after_navigation);
        refresh_menu(*menu);
        VERIFY(!menu_has_action(*menu, qstring_from_ak_string(expected_a_label)));
        VERIFY(!menu_has_action(*menu, qstring_from_ak_string(expected_z_label)));
        VERIFY(menu_has_action(*menu, "No commands for this page"));

        // The rest of customization-menu-only exercises the manager's real WebUI. Restore it
        // after the script page checks so those existing assertions still run against that UI.
        auto customization_url = URL::Parser::basic_parse("about:customization"sv);
        VERIFY(customization_url.has_value());
        tab->navigate(customization_url.release_value());
        pump_until([&] { return tab->is_loaded() && !tab->is_loading() && tab->view().url().serialize() == "about:customization"sv; }, std::chrono::seconds(15));
    }

    static void verify_identity_profile_menu(BrowserWindow& normal_window)
    {
        auto& application = Application::the();
        application.set_active_window(normal_window);

        auto find_profile_menu = [](BrowserWindow& window) -> QMenu& {
            auto* identity_menu = menu_bar_submenu_named(*window.menuBar(), "Identity");
            VERIFY(identity_menu);
            auto* profile_menu = submenu_named(*identity_menu, "This Tab: Use Profile");
            VERIFY(profile_menu);
            return *profile_menu;
        };

        auto& normal_profile_menu = find_profile_menu(normal_window);
        refresh_menu(normal_profile_menu);
        VERIFY(menu_has_action(normal_profile_menu, "Chrome Windows Desktop"));
        VERIFY(!menu_has_action(normal_profile_menu, "Private Session Only"));

        auto& private_window = application.new_window({ URL::about_blank() }, application.configuration_for_new_window(), BrowserWindow::IsPopupWindow::No, WebView::IsPrivate::Yes, nullptr, {}, ShowWindow::No);
        ScopeGuard destroy_private_window = [&] {
            application.set_active_window(normal_window);
            delete &private_window;
        };

        auto& private_service = private_window.session().identity_service();
        auto private_configuration = private_service.configuration();
        private_configuration.profiles.append({
            .id = "menu-private-only"_string,
            .label = "Private Session Only"_string,
            .group = "Harness"_string,
            .badge = {},
            .mode = WebView::IdentityProfileMode::Native,
            .user_agent = {},
            .navigator = {},
            .client_hints = {},
            .compatibility_mode = {},
        });
        MUST(private_service.replace_configuration(move(private_configuration), private_service.revision()));

        auto* private_tab = private_window.current_tab();
        VERIFY(private_tab);
        auto& private_view = private_tab->view();
        auto& private_profile_menu = find_profile_menu(private_window);
        application.set_active_window(private_window);
        refresh_menu(private_profile_menu);
        VERIFY(menu_has_action(private_profile_menu, "Private Session Only"));
        VERIFY(menu_has_action(private_profile_menu, "Chrome Windows Desktop"));

        QAction* stale_action = nullptr;
        for (auto* action : private_profile_menu.actions()) {
            if (action->menu() && action->menu()->title() == "Harness")
                stale_action = action_named(*action->menu(), "Private Session Only");
        }
        VERIFY(stale_action);

        private_configuration = private_service.configuration();
        private_configuration.profiles.remove_all_matching([](auto const& profile) { return profile.id == "menu-private-only"sv; });
        MUST(private_service.replace_configuration(move(private_configuration), private_service.revision()));

        QString warning_text;
        QTimer::singleShot(0, qApp, [&] {
            auto* message = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
            VERIFY(message);
            warning_text = message->text();
            message->accept();
        });
        stale_action->trigger();
        VERIFY(warning_text.contains("profile changed"));
        VERIFY(!private_service.tab_override(private_view.view_id()).has_value());

        refresh_menu(private_profile_menu);
        VERIFY(!menu_has_action(private_profile_menu, "Private Session Only"));

        application.set_active_window(normal_window);
        refresh_menu(normal_profile_menu);
        VERIFY(!menu_has_action(normal_profile_menu, "Private Session Only"));
        VERIFY(menu_has_action(normal_profile_menu, "Chrome Windows Desktop"));
    }

    static void verify_private_google_identity_import(BrowserWindow& normal_window)
    {
        auto& application = Application::the();
        auto& normal_service = normal_window.session().identity_service();
        auto normal_configuration_before = normal_service.configuration();
        auto normal_revision_before = normal_service.revision();
        auto imported_label = "Private Google import fixture"_string;

        auto& private_window = application.new_window({ URL::about_blank() }, application.configuration_for_new_window(), BrowserWindow::IsPopupWindow::No, WebView::IsPrivate::Yes, nullptr, {}, ShowWindow::No);
        ScopeGuard destroy_private_window = [&] {
            application.set_active_window(normal_window);
            delete &private_window;
        };
        VERIFY(private_window.is_private() == WebView::IsPrivate::Yes);
        VERIFY(&private_window.session() != &normal_window.session());
        auto& private_service = private_window.session().identity_service();
        auto private_revision_before = private_service.revision();
        VERIFY(private_service.configuration().profiles.size() == normal_configuration_before.profiles.size());

        auto* private_tab = private_window.current_tab();
        VERIFY(private_tab);
        private_tab->navigate(URL::Parser::basic_parse("about:identity"sv).value());
        pump_until([&] {
            return private_tab->is_loaded()
                && !private_tab->is_loading()
                && private_tab->url().serialize() == "about:identity"sv;
        },
            std::chrono::seconds(20));

        private_tab->view().run_javascript(R"JS(
            (() => {
                const source = JSON.stringify({ UserAgents: [{ title: "Private Google import fixture", ua_string: "Mozilla/5.0 (Private Import Fixture)" }] });
                window.confirm = () => true;
                const fail = message => { document.title = `private-google-import:error:${message}`; };
                const onMessage = event => {
                    const { name, data } = event.detail ?? {};
                    if (name === "identityError") {
                        document.removeEventListener("WebUIMessage", onMessage);
                        fail(data?.message ?? "identity error");
                        return;
                    }
                    if (name === "identityGoogleImportPreview") {
                        if (!data.profiles?.some(profile => profile.label === "Private Google import fixture")) {
                            document.removeEventListener("WebUIMessage", onMessage);
                            fail("preview did not contain imported fixture");
                            return;
                        }
                        const apply = document.getElementById("google-import-apply");
                        if (!apply || apply.disabled) {
                            document.removeEventListener("WebUIMessage", onMessage);
                            fail("preview was not applicable");
                            return;
                        }
                        apply.click();
                        return;
                    }
                    if (name === "identityState" && data.configuration?.profiles?.some(profile => profile.label === "Private Google import fixture")) {
                        document.removeEventListener("WebUIMessage", onMessage);
                        document.title = "private-google-import:applied";
                    }
                };
                const start = () => {
                    const profiles = document.getElementById("profiles");
                    const transfer = document.getElementById("transfer");
                    const preview = document.getElementById("google-import-preview");
                    if (!profiles || profiles.rows.length < 2 || !transfer || !preview) {
                        setTimeout(start, 10);
                        return;
                    }
                    document.addEventListener("WebUIMessage", onMessage);
                    transfer.value = source;
                    transfer.dispatchEvent(new Event("input", { bubbles: true }));
                    preview.click();
                };
                start();
            })();
        )JS"_string);

        pump_until([&] { return private_tab->title().startsWith(QStringLiteral("private-google-import:")); }, std::chrono::seconds(20));
        VERIFY(private_tab->title() == QStringLiteral("private-google-import:applied"));

        auto private_configuration_after = private_service.configuration();
        VERIFY(private_service.revision() == private_revision_before + 1);
        VERIFY(private_configuration_after.profiles.size() == normal_configuration_before.profiles.size() + 1);
        auto private_import = private_configuration_after.profiles.first_matching([&](auto const& profile) { return profile.label == imported_label; });
        VERIFY(private_import.has_value());
        VERIFY(private_import->mode == WebView::IdentityProfileMode::Replace);

        VERIFY(normal_service.revision() == normal_revision_before);
        auto normal_configuration_after = normal_service.configuration();
        VERIFY(normal_configuration_after.profiles.size() == normal_configuration_before.profiles.size());
        VERIFY(!normal_configuration_after.profiles.first_matching([&](auto const& profile) { return profile.label == imported_label; }).has_value());
    }

    static void verify_private_dashboard(BrowserWindow& normal_window)
    {
        auto& application = Application::the();
        VERIFY(normal_window.is_private() == WebView::IsPrivate::No);
        auto* normal_dashboard_tab = normal_window.current_tab();
        VERIFY(normal_dashboard_tab);
        auto dashboard_url = URL::Parser::basic_parse("about:newtab"sv).release_value();
        pump_until([&] { return !normal_dashboard_tab->is_loading() && normal_dashboard_tab->url() == dashboard_url; }, std::chrono::seconds(15));
        pump_until([&] { return normal_window.session().dashboard_store != nullptr; }, std::chrono::seconds(10));

        auto temporary_folder_id = Application::bookmark_store().add_folder("Dashboard callback-unavailable fixture"_string);
        ScopeGuard remove_temporary_folder = [&] { Application::bookmark_store().remove_item(temporary_folder_id); };
        auto saved_open_folder_callback = move(normal_dashboard_tab->view().on_open_bookmark_folder_as_stack);
        normal_dashboard_tab->view().on_open_bookmark_folder_as_stack = {};
        ScopeGuard restore_open_folder_callback = [&] { normal_dashboard_tab->view().on_open_bookmark_folder_as_stack = move(saved_open_folder_callback); };
        auto normal_dashboard_window_id = normal_window.session_window_id();
        VERIFY(normal_dashboard_window_id.has_value());
        auto normal_topology_before_rejection = bookmark_import_restart_signature(normal_window.session().tab_model(), *normal_dashboard_window_id);
        auto normal_counts_before_rejection = normal_window.session().tab_model().lifecycle_counts();
        auto normal_hosts_before_rejection = normal_window.session().tab_host_registry().host_count();
        StringBuilder unavailable_callback_script;
        unavailable_callback_script.append(R"JS(
            window.__unavailableBookmarkFolderResult = null;
            document.addEventListener('WebUIMessage', event => {
                if (event.detail?.name !== 'dashboardBookmarkStackResult' || event.detail.data?.requestId !== 701) return;
                window.__unavailableBookmarkFolderResult = event.detail.data;
                document.title = `bookmark-folder-unavailable:${event.detail.data.success}:${event.detail.data.message ?? ''}`;
            });
            ladybird.sendMessage('openDashboardBookmarkFolderAsStack', { requestId: 701, folderId: ')JS"sv);
        unavailable_callback_script.append(temporary_folder_id);
        unavailable_callback_script.append("', mode: 'background' });\n"sv);
        normal_dashboard_tab->view().run_javascript(MUST(unavailable_callback_script.to_string()));
        pump_until([&] { return normal_dashboard_tab->title().startsWith("bookmark-folder-unavailable:false:"); }, std::chrono::seconds(15));
        VERIFY(normal_dashboard_tab->title().contains("not attached to an available browser window"));
        VERIFY(bookmark_import_restart_signature(normal_window.session().tab_model(), *normal_dashboard_window_id) == normal_topology_before_rejection);
        auto normal_counts_after_rejection = normal_window.session().tab_model().lifecycle_counts();
        VERIFY(normal_counts_after_rejection.logical_tab_count == normal_counts_before_rejection.logical_tab_count);
        VERIFY(normal_counts_after_rejection.dormant_tab_count == normal_counts_before_rejection.dormant_tab_count);
        VERIFY(normal_counts_after_rejection.live_tab_count == normal_counts_before_rejection.live_tab_count);
        VERIFY(normal_counts_after_rejection.hibernated_tab_count == normal_counts_before_rejection.hibernated_tab_count);
        VERIFY(normal_counts_after_rejection.loading_tab_count == normal_counts_before_rejection.loading_tab_count);
        VERIFY(normal_counts_after_rejection.stack_count == normal_counts_before_rejection.stack_count);
        VERIFY(normal_window.session().tab_host_registry().host_count() == normal_hosts_before_rejection);
        auto normal_dashboard_before = MUST(normal_window.session().dashboard_store->load_state());
        VERIFY(normal_dashboard_before.revision == 0u);
        VERIFY(normal_dashboard_before.settings.get_string("notes"sv).value() == ""_string);

        auto blank_url = URL::about_blank();
        Vector<URL::URL> private_urls { dashboard_url, dashboard_url, blank_url, blank_url };
        auto& private_window = application.new_window(private_urls, application.configuration_for_new_window(), BrowserWindow::IsPopupWindow::No, WebView::IsPrivate::Yes, nullptr, {}, ShowWindow::No);
        ScopeGuard destroy_private_window = [&] {
            application.set_active_window(normal_window);
            delete &private_window;
        };
        VERIFY(private_window.is_private() == WebView::IsPrivate::Yes);
        VERIFY(&private_window.session() != &normal_window.session());
        VERIFY(private_window.tab_count() == 4);

        auto relay_dashboard_messages = [](Tab& tab) {
            tab.view().run_javascript(R"JS(
                document.addEventListener('WebUIMessage', event => {
                    const { name, data } = event.detail ?? {};
                    if (name === 'dashboardLoaded') {
                        window.__privateDashboardLoaded = data;
                        document.title = `private-dashboard:loaded:${data.storeRevision}`;
                    } else if (name === 'dashboardSaved') {
                        document.title = `private-dashboard:saved:${data.storeRevision}`;
                    } else if (name === 'dashboardError') {
                        if (data?.conflict)
                            document.title = `private-dashboard:conflict:${document.querySelector('#dashboard-status')?.textContent}:${document.querySelector('#widget-grid textarea[aria-label="Dashboard notes"]')?.value}`;
                        else
                            document.title = `private-dashboard:error:${data?.message ?? 'unknown'}`;
                    } else if (name === 'dashboardStats') {
                        if (!window.__suppressDashboardStatsTitleRelay)
                            document.title = `private-dashboard:stats:${data.reportedBlockedDecisionCount}:${data.blockingStatisticsEpoch}:${JSON.stringify(data.stackSummaries ?? [])}`;
                    } else if (name === 'dashboardStackActivationResult') {
                        document.title = `private-dashboard:activation:${data.success}:${data.message ?? ''}`;
                    } else if (name === 'dashboardBookmarkStackResult') {
                        document.title = `private-dashboard:bookmark-stack:${data.success}:${data.message ?? ''}`;
                    }
                });
                ladybird.sendMessage('loadDashboard', {});
            )JS"_string);
        };

        for (int index = 0; index < private_window.tab_count(); ++index) {
            auto* tab = private_window.tab_at(index);
            VERIFY(tab);
            pump_until([&] { return !tab->is_loading() && tab->url() == private_urls[index]; }, std::chrono::seconds(15));
        }
        auto* winner_tab = private_window.tab_at(0);
        auto* stale_tab = private_window.tab_at(1);
        VERIFY(winner_tab && stale_tab);
        relay_dashboard_messages(*winner_tab);
        relay_dashboard_messages(*stale_tab);
        pump_until([&] {
            return winner_tab->title().startsWith("private-dashboard:loaded:0")
                && stale_tab->title().startsWith("private-dashboard:loaded:0");
        },
            std::chrono::seconds(15));

        winner_tab->view().run_javascript(R"JS(
            const notes = document.querySelector('#widget-grid textarea[aria-label="Dashboard notes"]');
            notes.value = 'private page winner';
            notes.dispatchEvent(new Event('input', { bubbles: true }));
        )JS"_string);
        pump_until([&] { return winner_tab->title().startsWith("private-dashboard:saved:1"); }, std::chrono::seconds(15));

        stale_tab->view().run_javascript(R"JS(
            const notes = document.querySelector('#widget-grid textarea[aria-label="Dashboard notes"]');
            notes.value = 'private stale draft';
            notes.dispatchEvent(new Event('input', { bubbles: true }));
        )JS"_string);
        pump_until([&] { return stale_tab->title().startsWith("private-dashboard:conflict:"); }, std::chrono::seconds(15));
        VERIFY(stale_tab->title().contains("changed in another tab"));
        VERIFY(stale_tab->title().endsWith("private stale draft"));
        VERIFY(private_window.session().dashboard_store != nullptr);
        auto private_state = MUST(private_window.session().dashboard_store->load_state());
        VERIFY(private_state.revision == 1u);
        VERIFY(private_state.settings.get_string("notes"sv).value() == "private page winner"_string);
        auto normal_dashboard_after = MUST(normal_window.session().dashboard_store->load_state());
        VERIFY(normal_dashboard_after.revision == normal_dashboard_before.revision);
        VERIFY(normal_dashboard_after.settings.get_string("notes"sv).value() == normal_dashboard_before.settings.get_string("notes"sv).value());

        winner_tab->view().run_javascript(R"JS(
            const actions = document.querySelector('#favorite-folder-actions');
            const picker = document.querySelector('.folder-picker');
            document.title = `private-dashboard:folder-controls:${actions.hidden}:${picker.hidden}:${document.querySelector('#open-favorites-folder-stack').disabled}:${document.querySelector('#open-favorites-folder-background').disabled}`;
        )JS"_string);
        pump_until([&] { return winner_tab->title().startsWith("private-dashboard:folder-controls:"); }, std::chrono::seconds(15));
        VERIFY(winner_tab->title().contains("true:true:true:true"));

        auto private_window_id = private_window.session_window_id();
        VERIFY(private_window_id.has_value());
        auto private_topology_before_rejection = bookmark_import_restart_signature(private_window.session().tab_model(), *private_window_id);
        auto private_counts_before_rejection = private_window.session().tab_model().lifecycle_counts();
        auto private_hosts_before_rejection = private_window.session().tab_host_registry().host_count();
        winner_tab->view().run_javascript(MUST(String::formatted(
            "ladybird.sendMessage('openDashboardBookmarkFolderAsStack', {{ requestId: 702, folderId: '{}', mode: 'background' }});",
            temporary_folder_id)));
        pump_until([&] { return winner_tab->title().startsWith("private-dashboard:bookmark-stack:false:"); }, std::chrono::seconds(15));
        VERIFY(winner_tab->title().contains("unavailable in private browsing"));
        VERIFY(bookmark_import_restart_signature(private_window.session().tab_model(), *private_window_id) == private_topology_before_rejection);
        auto private_counts_after_rejection = private_window.session().tab_model().lifecycle_counts();
        VERIFY(private_counts_after_rejection.logical_tab_count == private_counts_before_rejection.logical_tab_count);
        VERIFY(private_counts_after_rejection.dormant_tab_count == private_counts_before_rejection.dormant_tab_count);
        VERIFY(private_counts_after_rejection.live_tab_count == private_counts_before_rejection.live_tab_count);
        VERIFY(private_counts_after_rejection.hibernated_tab_count == private_counts_before_rejection.hibernated_tab_count);
        VERIFY(private_counts_after_rejection.loading_tab_count == private_counts_before_rejection.loading_tab_count);
        VERIFY(private_counts_after_rejection.stack_count == private_counts_before_rejection.stack_count);
        VERIFY(private_window.session().tab_host_registry().host_count() == private_hosts_before_rejection);

        auto normal_blocked_count_before = normal_window.session().reported_blocked_decision_count();
        auto private_blocked_count_before = private_window.session().reported_blocked_decision_count();
        auto normal_statistics_epoch_before = normal_window.session().content_blocking_statistics_epoch();
        auto private_statistics_epoch_before = private_window.session().content_blocking_statistics_epoch();
        normal_window.session().add_reported_blocked_decision_count(7);
        private_window.session().add_reported_blocked_decision_count(3);
        normal_dashboard_tab->view().run_javascript(R"JS(
            document.addEventListener('WebUIMessage', event => {
                if (event.detail?.name === 'dashboardStats')
                    document.title = `normal-dashboard:reported-blocks:${event.detail.data.reportedBlockedDecisionCount}:${event.detail.data.blockingStatisticsEpoch}`;
            });
        )JS"_string);
        normal_dashboard_tab->view().run_javascript("ladybird.sendMessage('getDashboardStats', { includeStackSummaries: false });"_string);
        pump_until([&] { return normal_dashboard_tab->title().startsWith("normal-dashboard:reported-blocks:"); }, std::chrono::seconds(15));
        auto expected_normal_stats_title = QStringLiteral("normal-dashboard:reported-blocks:")
            + QString::number(static_cast<qulonglong>(normal_blocked_count_before + 7))
            + QStringLiteral(":")
            + QString::number(static_cast<qulonglong>(normal_statistics_epoch_before));
        VERIFY(normal_dashboard_tab->title() == expected_normal_stats_title);
        auto expected_private_stats_prefix = QStringLiteral("private-dashboard:stats:")
            + QString::number(static_cast<qulonglong>(private_blocked_count_before + 3))
            + QStringLiteral(":")
            + QString::number(static_cast<qulonglong>(private_statistics_epoch_before))
            + QStringLiteral(":");
        winner_tab->view().run_javascript("document.title = 'private-dashboard:waiting-for-count-stats';"_string);
        winner_tab->view().run_javascript("ladybird.sendMessage('getDashboardStats', { includeStackSummaries: false });"_string);
        pump_until([&] { return winner_tab->title().startsWith(expected_private_stats_prefix); }, std::chrono::seconds(15));
        VERIFY(winner_tab->title().startsWith(expected_private_stats_prefix));

        MUST(normal_window.session().clear_content_blocking_log());
        VERIFY(normal_window.session().reported_blocked_decision_count() == 0);
        VERIFY(normal_window.session().content_blocking_statistics_epoch() == normal_statistics_epoch_before + 1);
        VERIFY(private_window.session().reported_blocked_decision_count() == private_blocked_count_before + 3);
        VERIFY(private_window.session().content_blocking_statistics_epoch() == private_statistics_epoch_before);
        normal_dashboard_tab->view().run_javascript("document.title = 'normal-dashboard:waiting-for-reset-stats';"_string);
        normal_dashboard_tab->view().run_javascript("ladybird.sendMessage('getDashboardStats', { includeStackSummaries: false });"_string);
        pump_until([&] { return normal_dashboard_tab->title().startsWith("normal-dashboard:reported-blocks:0:"); }, std::chrono::seconds(15));
        VERIFY(normal_dashboard_tab->title() == qstring_from_ak_string(MUST(String::formatted("normal-dashboard:reported-blocks:0:{}", normal_statistics_epoch_before + 1))));
        winner_tab->view().run_javascript("document.title = 'private-dashboard:waiting-for-stats';"_string);
        winner_tab->view().run_javascript("ladybird.sendMessage('getDashboardStats', { includeStackSummaries: false });"_string);
        pump_until([&] { return winner_tab->title().startsWith(expected_private_stats_prefix); }, std::chrono::seconds(15));

        auto& model = private_window.session().tab_model();
        auto root_stack_id = WebView::StackId { 91'001 };
        auto nested_stack_id = WebView::StackId { 91'002 };
        auto* first_leaf_tab = private_window.tab_at(2);
        auto* second_leaf_tab = private_window.tab_at(3);
        VERIFY(first_leaf_tab && second_leaf_tab);
        auto first_leaf = first_leaf_tab->session_tab_id();
        auto second_leaf = second_leaf_tab->session_tab_id();
        VERIFY(first_leaf.has_value() && second_leaf.has_value());
        MUST(model.create_stack_with_tabs({ .id = root_stack_id, .window_id = *private_window_id, .name = "Private dashboard root"_string }, { *first_leaf, *second_leaf }));
        MUST(model.create_stack({ .id = nested_stack_id, .window_id = *private_window_id, .parent_stack = root_stack_id, .name = "Private dashboard nested"_string }));
        MUST(model.move_items({ WebView::ModelItemId::tab(*first_leaf), WebView::ModelItemId::tab(*second_leaf) }, *private_window_id, nested_stack_id, 0));

        winner_tab->view().run_javascript("document.title = 'private-dashboard:waiting-for-private-stack-summary';"_string);
        winner_tab->view().run_javascript("ladybird.sendMessage('getDashboardStats', { includeStackSummaries: true });"_string);
        pump_until([&] {
            return winner_tab->title().startsWith("private-dashboard:stats:")
                && winner_tab->title().contains("Private dashboard root")
                && winner_tab->title().contains("Private dashboard nested");
        },
            std::chrono::seconds(15));
        auto summary_title = winner_tab->title();
        VERIFY(summary_title.contains("Private dashboard root"));
        VERIFY(summary_title.contains("Private dashboard nested"));
        VERIFY(!summary_title.contains("Normal session marker"));

        auto normal_window_id = normal_window.session_window_id();
        VERIFY(normal_window_id.has_value());
        MUST(normal_window.session().tab_model().create_stack({ .id = WebView::StackId { 91'003 }, .window_id = *normal_window_id, .name = "Normal session marker"_string }));
        winner_tab->view().run_javascript("document.title = 'private-dashboard:waiting-for-normal-stack-exclusion';"_string);
        winner_tab->view().run_javascript("ladybird.sendMessage('getDashboardStats', { includeStackSummaries: true });"_string);
        pump_until([&] {
            return winner_tab->title().startsWith("private-dashboard:stats:")
                && winner_tab->title().contains("Private dashboard nested");
        },
            std::chrono::seconds(15));
        summary_title = winner_tab->title();
        VERIFY(!summary_title.contains("Normal session marker"));

        // The title relay updates native tab metadata and therefore the model revision.
        // Stop stats relays and wait for one final native title acknowledgment from both
        // dashboard pages before building the activation request's CAS revision.
        winner_tab->view().run_javascript("window.__suppressDashboardStatsTitleRelay = true; document.title = 'private-dashboard:ready-for-activation-winner';"_string);
        stale_tab->view().run_javascript("window.__suppressDashboardStatsTitleRelay = true; document.title = 'private-dashboard:ready-for-activation-stale';"_string);
        pump_until([&] {
            return winner_tab->title() == QStringLiteral("private-dashboard:ready-for-activation-winner")
                && stale_tab->title() == QStringLiteral("private-dashboard:ready-for-activation-stale");
        },
            std::chrono::seconds(15));

        auto activation_script = MUST(String::formatted(
            "ladybird.sendMessage('activateDashboardStack', {{ requestId: 71, stackId: '{}', windowId: '{}', modelRevision: '{}' }});",
            nested_stack_id.value, *private_window_id, model.revision()));
        winner_tab->view().run_javascript(activation_script);
        pump_until([&] { return winner_tab->title().startsWith("private-dashboard:activation:true:"); }, std::chrono::seconds(15));
        VERIFY(private_window.current_tab() == first_leaf_tab);
        VERIFY(private_window.current_tab()->session_tab_id().value() != *second_leaf);
    }

    static void verify_temporary_dynamic_rules(BrowserWindow& normal_window)
    {
        auto& application = Application::the();
        for (auto const& list : Application::settings().content_blocker_lists()) {
            if (list.enabled)
                Application::settings().set_content_blocker_list_enabled(list.identifier, false);
        }
        Application::settings().set_custom_content_blocker_filters({});
        Application::settings().set_content_blocker_enabled(true);
        auto base_rules = "source.test destination.test * noop\n"_string;
        MUST(application.set_dynamic_content_blocking_rules(base_rules));

        auto settings_url = URL::Parser::basic_parse("about:settings#blocking"sv).value();
        auto* normal_tab = normal_window.current_tab();
        VERIFY(normal_tab);
        normal_tab->navigate(settings_url);
        pump_until([&] { return !normal_tab->is_loading() && normal_tab->url() == settings_url; }, std::chrono::seconds(15));

        Vector<URL::URL> private_urls { settings_url };
        auto& private_window = application.new_window(private_urls, application.configuration_for_new_window(), BrowserWindow::IsPopupWindow::No, WebView::IsPrivate::Yes, nullptr, {}, ShowWindow::No);
        ScopeGuard destroy_private_window = [&] {
            application.set_active_window(normal_window);
            delete &private_window;
        };
        VERIFY(private_window.is_private() == WebView::IsPrivate::Yes);
        VERIFY(&private_window.session() != &normal_window.session());
        auto* private_tab = private_window.current_tab();
        VERIFY(private_tab);
        pump_until([&] { return !private_tab->is_loading() && private_tab->url() == settings_url; }, std::chrono::seconds(15));

        auto append_log_entry = [](WebView::BrowsingSession& session) {
            MUST(session.set_content_blocking_log_enabled(true));
            auto sequence = MUST(session.content_blocking_log().append({
                .action = WebView::ContentBlockingLogAction::Block,
                .request_type = WebView::ContentBlockingLogRequestType::Image,
                .tab_id = 1,
                .generation = 1,
                .destination_url = "https://destination.test/pixel"sv,
                .source_url = "https://source.test/page"sv,
                .matched_rule = {},
                .matched_list = {},
            }));
            VERIFY(sequence.has_value());
            return MUST(session.content_blocking_log_action_handle(sequence.value()));
        };
        auto normal_handle = append_log_entry(normal_window.session());
        auto private_handle = append_log_entry(private_window.session());

        auto send_action = [](Tab& tab, StringView entry_handle, StringView action, StringView lifetime, u64 request_id) {
            StringBuilder script;
            script.append("(function() {\n"sv);
            script.append(R"JS(
                window.__temporaryRuleResult = null;
                const receive = event => {
                    if (event.detail?.name !== 'dynamicRuleFromLogResult' || event.detail.data?.requestId !== )JS"sv);
            script.appendff("{}", request_id);
            script.append(") return;\n"sv);
            script.append(R"JS(
                    document.removeEventListener('WebUIMessage', receive);
                    window.__temporaryRuleResult = event.detail.data;
                    document.title = 'temporary-rule:' + event.detail.data.success + ':' + (event.detail.data.lifetime || 'none');
                };
                document.addEventListener('WebUIMessage', receive);
                document.title = 'temporary-rule:pending';
                ladybird.sendMessage('createDynamicRuleFromContentBlockingLog', {requestId: )JS"sv);
            script.appendff("{}", request_id);
            script.append(", entryHandle: '"sv);
            script.append(entry_handle);
            script.append("', action: '"sv);
            script.append(action);
            script.append("', lifetime: '"sv);
            script.append(lifetime);
            script.append("'});\n"sv);
            script.append("})();"sv);
            tab.view().run_javascript(MUST(script.to_string()));
        };
        auto wait_for_result = [](Tab& tab, QString const& expected_title) {
            BrowserWindowTabTestHarness::pump_until([&] { return tab.title() == expected_title; }, std::chrono::seconds(15));
        };

        auto normal_hosts_before = normal_window.session().tab_host_registry().host_count();
        auto private_hosts_before = private_window.session().tab_host_registry().host_count();
        send_action(*normal_tab, normal_handle, "allow"sv, "temporary"sv, 81);
        wait_for_result(*normal_tab, QStringLiteral("temporary-rule:true:temporary"));
        send_action(*private_tab, private_handle, "block"sv, "temporary"sv, 82);
        wait_for_result(*private_tab, QStringLiteral("temporary-rule:true:temporary"));

        auto normal_effective = Web::DynamicContentBlockingRules {};
        MUST(normal_effective.replace_rules(MUST(normal_window.session().effective_dynamic_blocking_rules(base_rules))));
        VERIFY(normal_effective.evaluate("https://source.test/"sv, "https://destination.test/pixel"sv, "image"sv).action == Web::DynamicBlockingAction::Allow);
        auto private_effective = Web::DynamicContentBlockingRules {};
        MUST(private_effective.replace_rules(MUST(private_window.session().effective_dynamic_blocking_rules(base_rules))));
        VERIFY(private_effective.evaluate("https://source.test/"sv, "https://destination.test/pixel"sv, "image"sv).action == Web::DynamicBlockingAction::Block);
        VERIFY(Application::settings().dynamic_content_blocking_rules() == base_rules);
        VERIFY(normal_window.session().temporary_dynamic_blocking_rules().size() == 1);
        VERIFY(private_window.session().temporary_dynamic_blocking_rules().size() == 1);
        VERIFY(normal_window.session().tab_host_registry().host_count() == normal_hosts_before);
        VERIFY(private_window.session().tab_host_registry().host_count() == private_hosts_before);

        send_action(*private_tab, private_handle, "allow"sv, "permanent"sv, 83);
        wait_for_result(*private_tab, QStringLiteral("temporary-rule:false:none"));
        VERIFY(Application::settings().dynamic_content_blocking_rules() == base_rules);

        private_tab->view().run_javascript(R"JS(
        (function() {
            window.__temporaryRevertResult = null;
            const receive = event => {
                if (event.detail?.name !== 'temporaryDynamicRuleResult') return;
                document.removeEventListener('WebUIMessage', receive);
                window.__temporaryRevertResult = event.detail.data;
                document.title = 'temporary-revert:' + event.detail.data.success;
            };
            document.addEventListener('WebUIMessage', receive);
            document.title = 'temporary-revert:pending';
            const row = document.querySelector('#temporary-dynamic-content-blocking-rules .content-blocking-log-entry');
            if (!row) throw new Error('temporary rule row was not rendered');
            row.querySelector('button').click();
        })();
        )JS"_string);
        wait_for_result(*private_tab, QStringLiteral("temporary-revert:true"));
        VERIFY(private_window.session().temporary_dynamic_blocking_rules().is_empty());
        auto reverted_effective = Web::DynamicContentBlockingRules {};
        MUST(reverted_effective.replace_rules(MUST(private_window.session().effective_dynamic_blocking_rules(base_rules))));
        VERIFY(reverted_effective.evaluate("https://source.test/"sv, "https://destination.test/pixel"sv, "image"sv).action == Web::DynamicBlockingAction::Noop);
        VERIFY(normal_window.session().temporary_dynamic_blocking_rules().size() == 1);

        // Make both the shared static policy and permanent dynamic base empty. Only the normal
        // session's temporary overlay should make its effective policy available.
        MUST(application.set_dynamic_content_blocking_rules({}));

        pump_until([&] {
            return application.content_blocker_snapshot_sync_state(normal_window.session()) == WebView::ContentBlockerSnapshotSyncState::Current
                && application.content_blocker_snapshot_sync_state(private_window.session()) == WebView::ContentBlockerSnapshotSyncState::Current;
        },
            std::chrono::seconds(15));

        VERIFY(!application.has_content_blocking_rules());
        VERIFY(application.has_content_blocking_rules(normal_window.session()));
        VERIFY(!application.has_content_blocking_rules(private_window.session()));

        auto status_url_bytes = (qEnvironmentVariable("LADYBIRD_TAB_IMPORT_URL_PREFIX") + QStringLiteral("snapshot-success")).toUtf8();
        auto status_url = URL::Parser::basic_parse(StringView { status_url_bytes.constData(), static_cast<size_t>(status_url_bytes.size()) });
        VERIFY(status_url.has_value());
        normal_tab->navigate(status_url.value());
        private_tab->navigate(status_url.value());
        pump_until([&] {
            return !normal_tab->is_loading() && normal_tab->url() == status_url.value()
                && !private_tab->is_loading() && private_tab->url() == status_url.value();
        },
            std::chrono::seconds(15));
        VERIFY(normal_tab->view().content_blocking_snapshot().state == WebView::ContentBlockingState::Enabled);
        VERIFY(private_tab->view().content_blocking_snapshot().state == WebView::ContentBlockingState::NoRules);
    }

    static Optional<WebView::TabModelSnapshot> stored_snapshot(BrowserWindow& window)
    {
        auto window_id = window.session_window_id();
        VERIFY(window_id.has_value());
        VERIFY(window.session().session_store);
        auto serialized = window.session().session_store->load_tab_model_snapshot(window_id.value());
        VERIFY(!serialized.is_error());
        if (!serialized.value().has_value())
            return {};
        auto snapshot = WebView::TabModelSnapshot::decode(serialized.value()->bytes_as_string_view());
        VERIFY(!snapshot.is_error());
        return snapshot.release_value();
    }

    template<typename Predicate>
    static void pump_until(Predicate&& predicate, std::chrono::milliseconds timeout)
    {
        auto deadline = Clock::now() + timeout;
        while (Clock::now() < deadline) {
            QApplication::processEvents();
            if (predicate())
                return;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        QApplication::processEvents();
        VERIFY(predicate());
    }

    static void pump_for(std::chrono::milliseconds duration)
    {
        auto deadline = Clock::now() + duration;
        while (Clock::now() < deadline) {
            QApplication::processEvents();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        QApplication::processEvents();
    }

    static void verify_snapshot_url(BrowserWindow& window, URL::URL const& expected_url)
    {
        auto snapshot = stored_snapshot(window);
        VERIFY(snapshot.has_value());
        VERIFY(snapshot->tabs.size() == 1);
        VERIFY(snapshot->tabs[0].record.url == expected_url);
    }

    static void verify_snapshot_during_navigation(BrowserWindow& restored_window)
    {
        auto& application = Application::the();
        auto import_prefix = ak_string_from_qstring(qEnvironmentVariable("LADYBIRD_TAB_IMPORT_URL_PREFIX"));
        VERIFY(!import_prefix.is_empty());
        auto success_text = MUST(String::formatted("{}snapshot-success", import_prefix));
        auto abort_text = MUST(String::formatted("{}snapshot-abort", import_prefix));
        auto success_url = parse_url(success_text.bytes_as_string_view());
        auto abort_url = parse_url(abort_text.bytes_as_string_view());

        auto& normal_window = application.new_window({ success_url }, application.configuration_for_new_window(), BrowserWindow::IsPopupWindow::No, WebView::IsPrivate::No, nullptr, {}, ShowWindow::No);
        ScopeGuard destroy_normal_window = [&] {
            application.set_active_window(restored_window);
            delete &normal_window;
        };
        auto* normal_tab = normal_window.current_tab();
        VERIFY(normal_tab);
        pump_until([&] { return normal_tab->is_loading(); }, std::chrono::seconds(5));
        pump_for(std::chrono::milliseconds(400));
        VERIFY(normal_tab->is_loading());
        verify_snapshot_url(normal_window, URL::about_blank());
        pump_until([&] { return !normal_tab->is_loading() && normal_tab->url() == success_url; }, std::chrono::seconds(15));
        pump_until([&] {
            auto snapshot = stored_snapshot(normal_window);
            return snapshot.has_value() && snapshot->tabs.size() == 1 && snapshot->tabs[0].record.url == success_url;
        },
            std::chrono::seconds(5));

        auto& private_window = application.new_window({ abort_url }, application.configuration_for_new_window(), BrowserWindow::IsPopupWindow::No, WebView::IsPrivate::Yes, nullptr, {}, ShowWindow::No);
        ScopeGuard destroy_private_window = [&] {
            application.set_active_window(restored_window);
            delete &private_window;
        };
        auto* private_tab = private_window.current_tab();
        VERIFY(private_tab);
        pump_until([&] { return private_tab->is_loading(); }, std::chrono::seconds(5));
        pump_for(std::chrono::milliseconds(400));
        VERIFY(private_tab->is_loading());
        verify_snapshot_url(private_window, URL::about_blank());
        private_tab->view().stop_loading();
        pump_until([&] { return !private_tab->is_loading(); }, std::chrono::seconds(5));
        auto actual_committed_url = private_tab->url();
        VERIFY(actual_committed_url != abort_url);
        verify_snapshot_url(private_window, actual_committed_url);

        outln("PASS: normal snapshot URL advances only after success; the private in-memory snapshot follows its actual committed URL after cancellation.");
    }

    static QMenu& active_menu()
    {
        auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        VERIFY(menu);
        return *menu;
    }

    static void click_action(QMenu& menu, QAction& action)
    {
        auto rect = menu.actionGeometry(&action);
        VERIFY(rect.isValid());
        auto position = QPointF(rect.center());
        auto global_position = QPointF(menu.mapToGlobal(rect.center()));
        QMouseEvent press(QEvent::MouseButtonPress, position, global_position, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(&menu, &press);
        QMouseEvent release(QEvent::MouseButtonRelease, position, global_position, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(&menu, &release);
    }

    static void click_tab_with_modifiers(TabStripView& view, WebView::SessionTabId id, Qt::KeyboardModifiers modifiers)
    {
        auto rect = view.item_rect_global(WebView::ModelItemId::tab(id));
        VERIFY(rect.has_value());
        auto point = view.viewport()->mapFromGlobal(rect->center());
        auto global = view.viewport()->mapToGlobal(point);
        QMouseEvent press(QEvent::MouseButtonPress, QPointF(point), QPointF(point), QPointF(global), Qt::LeftButton, Qt::LeftButton, modifiers);
        QApplication::sendEvent(view.viewport(), &press);
        QMouseEvent release(QEvent::MouseButtonRelease, QPointF(point), QPointF(point), QPointF(global), Qt::LeftButton, Qt::NoButton, modifiers);
        QApplication::sendEvent(view.viewport(), &release);
    }

    static void send_key_to_focused_strip(TabStripView& view, int key, Qt::KeyboardModifiers modifiers)
    {
        auto* top_level = view.window();
        top_level->raise();
        top_level->activateWindow();
        QApplication::processEvents();
        view.setFocus(Qt::OtherFocusReason);
        QApplication::processEvents();
        auto* focused_widget = QApplication::focusWidget();
        // Qt configurations may focus either the scroll area or its viewport proxy. Dispatch
        // to whichever widget actually owns focus, and reject any unrelated focus target.
        if (focused_widget != &view && focused_widget != view.viewport()) {
            std::fprintf(stderr,
                "[tabs-harness] focus mismatch view=%p viewport=%p proxy=%p focus=%p focus_class=%s active=%p top_level=%p active_window=%d view_visible=%d viewport_visible=%d focus_policy=%d\n",
                static_cast<void*>(&view), static_cast<void*>(view.viewport()), static_cast<void*>(view.focusProxy()), static_cast<void*>(focused_widget),
                focused_widget ? focused_widget->metaObject()->className() : "(null)", static_cast<void*>(QApplication::activeWindow()), static_cast<void*>(top_level),
                top_level->isActiveWindow(), view.isVisible(), view.viewport()->isVisible(), static_cast<int>(view.focusPolicy()));
            std::fflush(stderr);
        }
        VERIFY(focused_widget == &view || focused_widget == view.viewport());
        QKeyEvent event(QEvent::KeyPress, key, modifiers);
        QApplication::sendEvent(focused_widget, &event);
    }

    static void run_create_stack_selection_menu(BrowserWindow& window, Vector<WebView::SessionTabId> ids, String name, bool pin_second_before_click)
    {
        VERIFY(ids.size() >= 2u);
        // When requested, pin the second tab before the menu is built so the selection action is
        // disabled: a pinned tab cannot take part in a stack.
        if (pin_second_before_click) {
            auto changed = window.session().tab_model().set_pinned(ids[1], true);
            VERIFY(!changed.is_error());
        }
        bool menu_inspected = false;
        bool selection_action_clicked = false;
        QTimer::singleShot(0, &window, [&] {
            auto& menu = active_menu();
            // A multi-selection must never offer the singular "from This Tab…" action.
            VERIFY(!action_named(menu, "Create Stack from This Tab…"));
            VERIFY(!action_named(menu, "Create Sub-Stack from This Tab…"));
            auto* action = action_named(menu, "Create Stack from Selected Tabs…");
            if (!action)
                action = action_named(menu, "Create Sub-Stack from Selected Tabs…");
            VERIFY(action);
            menu_inspected = true;
            if (pin_second_before_click) {
                VERIFY(!action->isEnabled());
                menu.close();
                return;
            }
            VERIFY(action->isEnabled());
            click_action(menu, *action);
            selection_action_clicked = true;
        });
        QTimer::singleShot(5000, &window, [&] {
            if (auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget()))
                menu->close();
        });
        window.show_model_item_context_menu(WebView::ModelItemId::tab(ids[0]), window.mapToGlobal(QPoint { 80, 80 }));
        VERIFY(menu_inspected);
        if (pin_second_before_click)
            return;
        VERIFY(selection_action_clicked);
        // The stack is created immediately with a default name; rename it through the inline editor.
        QApplication::processEvents();
        auto* editor = window.findChild<QLineEdit*>(QStringLiteral("LadybirdStackNameEditor"));
        if (!editor)
            editor = window.m_stack_name_editor.data();
        VERIFY(editor);
        editor->setText(qstring_from_ak_string(name));
        window.commit_stack_name_edit();
        VERIFY(window.m_stack_name_editor.isNull());
    }

    static void verify_large_multi_selection_cycle(BrowserWindow& window, Optional<WebView::StackId> existing_stack)
    {
        auto& model = window.session().tab_model();
        auto parent = existing_stack;
        auto original_children = model.children(window.m_logical_window_id, parent);
        Vector<WebView::SessionTabId> leaves;
        for (auto item : original_children) {
            if (item.kind != WebView::ModelItemId::Kind::Tab)
                continue;
            auto const* record = model.tab(item.value);
            if (record && record->window_id == window.m_logical_window_id && !record->pinned)
                leaves.append(record->id);
        }
        VERIFY(leaves.size() == 3000u);

        auto& strip = window.m_tabs_container->tab_strip();
        strip.set_mode(TabStackStrip::Mode::Horizontal);
        auto active = model.active_tab(window.m_logical_window_id);
        VERIFY(active.has_value());
        auto* active_host = window.session().tab_host_registry().host(active.value());
        VERIFY(active_host);
        auto current = window.m_tabs_container->current_tab_id();
        VERIFY(current.has_value());
        auto hosts_before = window.session().tab_host_registry().host_count();
        auto counts_before = model.lifecycle_counts();
        auto revision_before = model.revision();

        auto focused_leaf = WebView::ModelItemId::tab(leaves[0]);
        auto& view = parent.has_value() ? strip.secondary_strip() : strip.primary_strip();
        if (parent.has_value())
            strip.set_current_tab(leaves[0]);
        else
            view.set_selected(focused_leaf);
        QApplication::processEvents();
        strip.clear_multi_selection();
        view.set_selected(focused_leaf);

        auto selection_started = Clock::now();
        send_key_to_focused_strip(view, Qt::Key_A, Qt::ControlModifier);
        auto selection_elapsed = std::chrono::duration<double, std::milli>(Clock::now() - selection_started).count();
        VERIFY(strip.selected_tab_ids() == leaves);
        VERIFY(model.revision() == revision_before);
        VERIFY(model.active_tab(window.m_logical_window_id) == active);
        VERIFY(window.m_tabs_container->current_tab_id() == current);
        VERIFY(window.session().tab_host_registry().host(active.value()) == active_host);
        VERIFY(window.session().tab_host_registry().host_count() == hosts_before);
        VERIFY(model.lifecycle_counts().live_tab_count == counts_before.live_tab_count);
        VERIFY(model.lifecycle_counts().dormant_tab_count == counts_before.dormant_tab_count);

        auto stack_count_before = model.stack_count();
        auto group_started = Clock::now();
        run_create_stack_selection_menu(window, leaves, "Harness 3k Group"_string, false);
        auto group_elapsed = std::chrono::duration<double, std::milli>(Clock::now() - group_started).count();
        VERIFY(model.stack_count() == stack_count_before + 1);
        // Create bumps the revision once and committing the rename bumps it once more.
        VERIFY(model.revision() == revision_before + 2);
        Optional<WebView::StackId> created;
        for (auto item : model.children(window.m_logical_window_id, parent)) {
            if (item.kind != WebView::ModelItemId::Kind::Stack)
                continue;
            auto const* stack = model.stack({ item.value });
            if (stack && stack->name == "Harness 3k Group"sv)
                created = stack->id;
        }
        VERIFY(created.has_value());
        VERIFY(model.children(window.m_logical_window_id, created.value()) == [&] {
            Vector<WebView::ModelItemId> expected;
            for (auto id : leaves)
                expected.append(WebView::ModelItemId::tab(id));
            return expected;
        }());
        VERIFY(model.active_tab(window.m_logical_window_id) == active);
        VERIFY(window.m_tabs_container->current_tab_id() == current);
        VERIFY(window.session().tab_host_registry().host(active.value()) == active_host);
        VERIFY(window.session().tab_host_registry().host_count() == hosts_before);
        VERIFY(model.lifecycle_counts().live_tab_count == counts_before.live_tab_count);
        VERIFY(model.lifecycle_counts().dormant_tab_count == counts_before.dormant_tab_count);

        auto ungroup_started = Clock::now();
        QTimer::singleShot(0, &window, [] {
            auto& menu = active_menu();
            auto* action = action_named(menu, "Ungroup Stack");
            VERIFY(action && action->isEnabled());
            click_action(menu, *action);
        });
        window.show_model_item_context_menu(WebView::ModelItemId::stack(created.value()), window.mapToGlobal(QPoint { 80, 80 }));
        auto ungroup_elapsed = std::chrono::duration<double, std::milli>(Clock::now() - ungroup_started).count();
        VERIFY(!model.stack(created.value()));
        VERIFY(model.revision() == revision_before + 3);
        VERIFY(model.children(window.m_logical_window_id, parent) == original_children);
        VERIFY(model.active_tab(window.m_logical_window_id) == active);
        VERIFY(window.m_tabs_container->current_tab_id() == current);
        VERIFY(window.session().tab_host_registry().host(active.value()) == active_host);
        VERIFY(window.session().tab_host_registry().host_count() == hosts_before);
        VERIFY(model.lifecycle_counts().live_tab_count == counts_before.live_tab_count);
        VERIFY(model.lifecycle_counts().dormant_tab_count == counts_before.dormant_tab_count);
        strip.clear_multi_selection();
        outln("PASS: 3,000-tab Ctrl+A selected {} siblings in {:.2f} ms; production create/ungroup took {:.2f}/{:.2f} ms and restored exact topology.", leaves.size(), selection_elapsed, group_elapsed, ungroup_elapsed);
    }

    static WebView::StackId verify_multi_selection_stack_creation(BrowserWindow& window, WebView::StackId parent_stack)
    {
        auto& model = window.session().tab_model();
        auto siblings = model.children(window.m_logical_window_id, parent_stack);
        Vector<WebView::SessionTabId> leaves;
        for (auto item : siblings) {
            if (item.kind != WebView::ModelItemId::Kind::Tab)
                continue;
            auto* record = model.tab(item.value);
            if (record && !record->pinned && record->lifecycle == WebView::TabLifecycle::Dormant) {
                leaves.append(record->id);
                if (leaves.size() == 2)
                    break;
            }
        }
        VERIFY(leaves.size() == 2u);
        auto& strip = window.m_tabs_container->tab_strip();
        window.m_tabs_container->set_mode(TabStackStrip::Mode::Horizontal);
        strip.set_current_tab(leaves[0]);
        QApplication::processEvents();
        auto& view = strip.secondary_strip();
        strip.clear_multi_selection();
        click_tab_with_modifiers(view, leaves[0], Qt::ControlModifier);
        click_tab_with_modifiers(view, leaves[1], Qt::ShiftModifier);
        VERIFY(strip.selected_tab_ids() == leaves);
        // One caller-level spot check of the multi-select menu rule: with two tabs selected the
        // singular "from This Tab…" action must be absent. (run_create_stack_selection_menu
        // asserts the same on each invocation.)
        QTimer::singleShot(0, &window, [&] {
            auto& menu = active_menu();
            VERIFY(!action_named(menu, "Create Stack from This Tab…"));
            VERIFY(!action_named(menu, "Create Sub-Stack from This Tab…"));
            for (auto const* label : { "Tile to the Right", "Tile to the Bottom", "Untile Tab" }) {
                auto* action = action_named(menu, QString::fromLatin1(label));
                VERIFY(action && action->isVisible());
            }
            menu.close();
        });
        window.show_model_item_context_menu(WebView::ModelItemId::tab(leaves[0]), window.mapToGlobal(QPoint { 80, 80 }));

        auto old_stack_count = model.stack_count();
        auto old_children = model.children(window.m_logical_window_id, parent_stack);
        auto old_active = model.active_tab(window.m_logical_window_id);
        VERIFY(old_active.has_value());
        auto* old_active_host = window.session().tab_host_registry().host(*old_active);
        VERIFY(old_active_host);
        auto old_current = window.m_tabs_container->current_tab_id();
        VERIFY(old_current.has_value());
        auto old_hosts = window.session().tab_host_registry().host_count();
        auto old_counts = model.lifecycle_counts();

        // pin_second_before_click pins leaves[1] before the menu is built, so the selection action
        // is disabled (a pinned tab cannot form a stack) and is never clicked. No stack is created
        // and the topology stays untouched.
        run_create_stack_selection_menu(window, leaves, "Must Not Commit"_string, true);
        VERIFY(model.stack_count() == old_stack_count);
        VERIFY(model.children(window.m_logical_window_id, parent_stack) == old_children);
        VERIFY(model.tab(leaves[1])->pinned);
        MUST(model.set_pinned(leaves[1], false));
        strip.clear_multi_selection();
        view.set_selected(WebView::ModelItemId::tab(leaves[0]));
        send_key_to_focused_strip(view, Qt::Key_Space, Qt::ControlModifier);
        VERIFY(strip.selected_tab_ids() == (Vector<WebView::SessionTabId> { leaves[0] }));
        // Move strip focus to the second row without activating it; Ctrl+Space on the focused
        // widget should add it while preserving the first toggle.
        view.set_selected(WebView::ModelItemId::tab(leaves[1]));
        send_key_to_focused_strip(view, Qt::Key_Space, Qt::ControlModifier);
        VERIFY(strip.selected_tab_ids() == leaves);

        auto revision_before_success = model.revision();
        run_create_stack_selection_menu(window, leaves, "Selected Group"_string, false);
        VERIFY(model.stack_count() == old_stack_count + 1);
        // Create bumps the revision once and committing the rename bumps it once more.
        VERIFY(model.revision() == revision_before_success + 2);
        Optional<WebView::StackId> created_stack;
        for (auto child : model.children(window.m_logical_window_id, parent_stack)) {
            if (child.kind != WebView::ModelItemId::Kind::Stack)
                continue;
            auto* candidate = model.stack({ child.value });
            if (candidate && candidate->name == "Selected Group"sv)
                created_stack = candidate->id;
        }
        VERIFY(created_stack.has_value());
        VERIFY(model.children(window.m_logical_window_id, created_stack.value()) == (Vector<WebView::ModelItemId> { WebView::ModelItemId::tab(leaves[0]), WebView::ModelItemId::tab(leaves[1]) }));
        VERIFY(model.active_tab(window.m_logical_window_id) == old_active);
        VERIFY(window.session().tab_host_registry().host(*old_active) == old_active_host);
        VERIFY(window.m_tabs_container->current_tab_id() == old_current);
        VERIFY(window.session().tab_host_registry().host_count() == old_hosts);
        VERIFY(model.lifecycle_counts().live_tab_count == old_counts.live_tab_count);
        VERIFY(model.lifecycle_counts().dormant_tab_count == old_counts.dormant_tab_count);

        // Exercise Ctrl+A through the focused production strip route on this small sibling set,
        // then invoke the real Create Stack from Selected Tabs menu. Ungroup the temporary nested
        // result afterward so the independent restart fixture retains its exact two-leaf shape.
        strip.set_current_tab(leaves[0]);
        QApplication::processEvents();
        auto& selected_stack_view = strip.secondary_strip();
        selected_stack_view.set_selected(WebView::ModelItemId::tab(leaves[0]));
        auto before_ctrl_a_revision = model.revision();
        send_key_to_focused_strip(selected_stack_view, Qt::Key_A, Qt::ControlModifier);
        VERIFY(strip.selected_tab_ids() == leaves);
        VERIFY(model.revision() == before_ctrl_a_revision);
        VERIFY(model.active_tab(window.m_logical_window_id) == old_active);
        VERIFY(window.session().tab_host_registry().host(*old_active) == old_active_host);
        VERIFY(window.session().tab_host_registry().host_count() == old_hosts);
        VERIFY(model.lifecycle_counts().live_tab_count == old_counts.live_tab_count);
        VERIFY(model.lifecycle_counts().dormant_tab_count == old_counts.dormant_tab_count);

        run_create_stack_selection_menu(window, leaves, "Ctrl+A Group"_string, false);
        Optional<WebView::StackId> ctrl_a_stack;
        for (auto child : model.children(window.m_logical_window_id, created_stack.value())) {
            if (child.kind != WebView::ModelItemId::Kind::Stack)
                continue;
            auto const* candidate = model.stack({ child.value });
            if (candidate && candidate->name == "Ctrl+A Group"sv)
                ctrl_a_stack = candidate->id;
        }
        VERIFY(ctrl_a_stack.has_value());
        VERIFY(model.children(window.m_logical_window_id, ctrl_a_stack.value()) == (Vector<WebView::ModelItemId> { WebView::ModelItemId::tab(leaves[0]), WebView::ModelItemId::tab(leaves[1]) }));
        VERIFY(model.active_tab(window.m_logical_window_id) == old_active);
        VERIFY(window.session().tab_host_registry().host(*old_active) == old_active_host);
        VERIFY(window.session().tab_host_registry().host_count() == old_hosts);
        VERIFY(model.lifecycle_counts().live_tab_count == old_counts.live_tab_count);
        VERIFY(model.lifecycle_counts().dormant_tab_count == old_counts.dormant_tab_count);

        QTimer::singleShot(0, &window, [] {
            auto& menu = active_menu();
            auto* ungroup = action_named(menu, "Ungroup Stack");
            VERIFY(ungroup && ungroup->isEnabled());
            click_action(menu, *ungroup);
        });
        window.show_model_item_context_menu(WebView::ModelItemId::stack(ctrl_a_stack.value()), window.mapToGlobal(QPoint { 80, 80 }));
        VERIFY(!model.stack(ctrl_a_stack.value()));
        VERIFY(model.children(window.m_logical_window_id, created_stack.value()) == (Vector<WebView::ModelItemId> { WebView::ModelItemId::tab(leaves[0]), WebView::ModelItemId::tab(leaves[1]) }));
        VERIFY(model.active_tab(window.m_logical_window_id) == old_active);
        VERIFY(window.session().tab_host_registry().host(*old_active) == old_active_host);
        VERIFY(window.session().tab_host_registry().host_count() == old_hosts);
        VERIFY(model.lifecycle_counts().live_tab_count == old_counts.live_tab_count);
        VERIFY(model.lifecycle_counts().dormant_tab_count == old_counts.dormant_tab_count);
        strip.set_current_tab(old_current.value());
        VERIFY(window.m_tabs_container->current_tab_id() == old_current);
        strip.clear_multi_selection();
        outln("PASS: focused Ctrl+A selected same-parent siblings and the production Create Stack action preserved active host and lifecycle.");
        return created_stack.value();
    }

    static void measure_dismiss_menus(BrowserWindow& window, WebView::StackId stack_id, size_t count)
    {
        Vector<double> samples;
        samples.ensure_capacity(count);
        for (size_t i = 0; i < count; ++i) {
            log_harness_iteration("menu dismiss entering QMenu::exec", i);
            auto start = Clock::now();
            QTimer::singleShot(0, &window, [i] {
                log_harness_iteration("menu dismiss timer fired", i);
                auto& menu = active_menu();
                menu.close();
            });
            window.show_model_item_context_menu(WebView::ModelItemId::stack(stack_id), window.mapToGlobal(QPoint { 80, 80 }));
            log_harness_iteration("menu dismiss returned from QMenu::exec", i);
            samples.append(std::chrono::duration<double, std::milli>(Clock::now() - start).count());
        }
        report_percentiles("stack context menu open/dismiss"sv, samples, 100.0, {});
    }

    static Vector<double> measure_collapse_expand(BrowserWindow& window, WebView::StackId stack_id, size_t count)
    {
        Vector<double> samples;
        samples.ensure_capacity(count);
        auto& model = window.session().tab_model();
        for (size_t i = 0; i < count; ++i) {
            auto const* stack = model.stack(stack_id);
            VERIFY(stack);
            auto expected_collapsed = !stack->collapsed;
            auto start = Clock::now();
            log_harness_iteration("collapse entering QMenu::exec", i);
            QTimer::singleShot(0, &window, [stack_id, i] {
                log_harness_iteration("collapse timer fired", i);
                auto& menu = active_menu();
                auto* stack_action = action_named(menu, "Collapse Stack");
                if (!stack_action)
                    stack_action = action_named(menu, "Expand Stack");
                VERIFY(stack_action);
                click_action(menu, *stack_action);
            });
            window.show_model_item_context_menu(WebView::ModelItemId::stack(stack_id), window.mapToGlobal(QPoint { 80, 80 }));
            log_harness_iteration("collapse returned from QMenu::exec", i);
            QApplication::processEvents();
            samples.append(std::chrono::duration<double, std::milli>(Clock::now() - start).count());
            auto const* updated_stack = model.stack(stack_id);
            VERIFY(updated_stack);
            VERIFY(updated_stack->collapsed == expected_collapsed);
        }
        return samples;
    }

    static QAction* move_to_window_action(QMenu& menu, WebView::SessionWindowId id)
    {
        for (auto* action : menu.actions()) {
            if (action->objectName() == QStringLiteral("MoveTabToWindowAction") && action->data().toLongLong() == id)
                return action;
        }
        return nullptr;
    }

    static void choose_existing_window_from_context_menu(BrowserWindow& source, WebView::SessionTabId tab_id, WebView::SessionWindowId target_id, Function<void()> before_select = {})
    {
        bool target_submenu_opened = false;
        bool target_action_clicked = false;
        bool failsafe_fired = false;
        bool submenu_readiness_callback_queued = false;
        QMetaObject::Connection submenu_show_connection;
        QTimer failsafe;
        failsafe.setSingleShot(true);
        QObject::connect(&failsafe, &QTimer::timeout, &source, [&] {
            failsafe_fired = true;
            if (auto* popup = qobject_cast<QMenu*>(QApplication::activePopupWidget()))
                popup->close();
        });
        failsafe.start(5000);

        QTimer::singleShot(0, &source, [&] {
            auto& menu = active_menu();
            auto* submenu = menu.findChild<QMenu*>("MoveToExistingWindowSubmenu");
            auto* parent_action = action_named(menu, "Move to Window");
            VERIFY(submenu && parent_action && parent_action->isEnabled());
            QPointer<QMenu> menu_guard(&menu);
            QPointer<QMenu> submenu_guard(submenu);
            submenu_show_connection = QObject::connect(submenu, &QMenu::aboutToShow, &menu, [menu_guard, submenu_guard, &submenu_readiness_callback_queued, &target_submenu_opened, &target_action_clicked, &before_select, target_id] {
                if (submenu_readiness_callback_queued)
                    return;
                submenu_readiness_callback_queued = true;
                // aboutToShow is the causal signal that the real parent action
                // opened this submenu. Defer one event turn so visibility and
                // native geometry are established before selecting its action.
                QTimer::singleShot(0, submenu_guard, [menu_guard, submenu_guard, &target_submenu_opened, &target_action_clicked, &before_select, target_id] {
                    if (!menu_guard || !submenu_guard || !submenu_guard->isVisible()) {
                        if (menu_guard)
                            menu_guard->close();
                        return;
                    }
                    target_submenu_opened = true;
                    auto* target_action = move_to_window_action(*submenu_guard, target_id);
                    VERIFY(target_action && target_action->isEnabled());
                    if (before_select)
                        before_select();
                    click_action(*submenu_guard, *target_action);
                    target_action_clicked = true;
                });
            });
            click_action(menu, *parent_action);
        });
        source.show_model_item_context_menu(WebView::ModelItemId::tab(tab_id), source.mapToGlobal(QPoint { 80, 80 }));
        QObject::disconnect(submenu_show_connection);
        failsafe.stop();
        VERIFY(!failsafe_fired);
        VERIFY(target_submenu_opened);
        VERIFY(target_action_clicked);
    }

    static void verify_move_to_existing_window(BrowserWindow& source)
    {
        auto& application = Application::the();
        auto& model = source.session().tab_model();
        auto& registry = source.session().tab_host_registry();
        auto source_window_id = source.m_logical_window_id;

        auto spare_id = source.create_logical_tab_record(URL::about_blank(), "Window transfer spare"_string, false, false);
        VERIFY(spare_id.has_value());

        Vector<URL::URL> target_initial_urls { URL::about_blank() };
        auto& target = application.new_window(target_initial_urls, application.configuration_for_new_window(), BrowserWindow::IsPopupWindow::No, WebView::IsPrivate::No, nullptr, {}, ShowWindow::Yes);
        VERIFY(&target.session() == &source.session());
        VERIFY(target.is_private() == source.is_private());

        Vector<URL::URL> private_initial_urls { URL::about_blank() };
        auto& private_window = application.new_window(private_initial_urls, application.configuration_for_new_window(), BrowserWindow::IsPopupWindow::No, WebView::IsPrivate::Yes, nullptr, {}, ShowWindow::Yes);
        VERIFY(&private_window.session() != &source.session());

        // Make the same-session destination contain a stack so append handling
        // is exercised against mixed root children, not only a flat window.
        auto target_tab_id = target.current_tab()->logical_tab_id();
        auto* target_initial_host = target.tab_host_for_id(target_tab_id);
        VERIFY(target_initial_host);
        auto target_stack_id = target.unused_stack_id();
        VERIFY(target_stack_id.has_value());
        MUST(model.create_stack({ .id = target_stack_id.value(), .window_id = target.m_logical_window_id, .name = "Window transfer destination stack"_string }));
        MUST(model.move_items({ WebView::ModelItemId::tab(target_tab_id) }, target.m_logical_window_id, target_stack_id.value(), 0, true));

        auto dormant_id = Optional<WebView::SessionTabId> {};
        for (auto child : model.children(source_window_id)) {
            if (child.kind != WebView::ModelItemId::Kind::Tab)
                continue;
            auto const* record = model.tab(child.value);
            if (record && record->lifecycle == WebView::TabLifecycle::Dormant) {
                dormant_id = record->id;
                break;
            }
        }
        VERIFY(dormant_id.has_value());
        auto* current_live_tab = source.current_tab();
        VERIFY(current_live_tab && current_live_tab->is_loaded());
        auto live_id = current_live_tab->logical_tab_id();
        VERIFY(live_id != dormant_id.value());

        // Realize a folder menu before moving its owning Tab. The native
        // actions must resolve the BrowserWindow from their original bar at
        // activation time, after that bar has been reparented into target.
        auto& bookmark_store = WebView::Application::bookmark_store();
        auto moved_tab_folder_id = bookmark_store.add_folder("Moved Tab Bookmark Origin"_string);
        ScopeGuard remove_moved_tab_folder = [&] { bookmark_store.remove_item(moved_tab_folder_id); };
        auto* moved_tab_folder_menu = bookmark_toolbar_menu_for_id(source, moved_tab_folder_id);
        VERIFY(moved_tab_folder_menu && moved_tab_folder_menu->actions().isEmpty());
        moved_tab_folder_menu->popup(source.mapToGlobal(QPoint { 80, 80 }));
        QApplication::processEvents();
        QMenu* moved_folder_action_menu = nullptr;
        QPointer<QAction> moved_tab_folder_action = find_folder_menu_action(*moved_tab_folder_menu, qstring_from_ak_string(moved_tab_folder_id), QStringLiteral("Open Folder as Stack in Background"), moved_folder_action_menu);
        VERIFY(moved_tab_folder_action && moved_folder_action_menu);
        moved_tab_folder_menu->close();
        QApplication::processEvents();

        application.set_active_window(source);
        auto old_hosts = registry.host_count();
        auto old_live_count = model.lifecycle_counts().live_tab_count;
        auto old_source_active = model.active_tab(source_window_id);
        auto old_target_active = model.active_tab(target.m_logical_window_id);
        bool private_window_listed = false;
        QTimer::singleShot(0, &source, [&] {
            auto& menu = active_menu();
            auto* submenu = menu.findChild<QMenu*>("MoveToExistingWindowSubmenu");
            VERIFY(submenu);
            for (auto* action : submenu->actions()) {
                if (action->objectName() == QStringLiteral("MoveTabToWindowAction") && action->data().toLongLong() == private_window.m_logical_window_id)
                    private_window_listed = true;
            }
            menu.close();
        });
        source.show_model_item_context_menu(WebView::ModelItemId::tab(dormant_id.value()), source.mapToGlobal(QPoint { 80, 80 }));
        VERIFY(!private_window_listed);

        choose_existing_window_from_context_menu(source, dormant_id.value(), target.m_logical_window_id);
        auto const* moved_dormant = model.tab(dormant_id.value());
        VERIFY(moved_dormant && moved_dormant->window_id == target.m_logical_window_id);
        VERIFY(moved_dormant->lifecycle == WebView::TabLifecycle::Dormant);
        VERIFY(!registry.host(dormant_id.value()));
        VERIFY(!target.tab_host_for_id(dormant_id.value()));
        VERIFY(registry.host_count() == old_hosts);
        VERIFY(model.lifecycle_counts().live_tab_count == old_live_count);
        VERIFY(model.active_tab(source_window_id) == old_source_active);
        VERIFY(model.active_tab(target.m_logical_window_id) == old_target_active);

        auto* live_host = source.tab_host_for_id(live_id);
        VERIFY(live_host == current_live_tab);
        auto* live_page = &live_host->view().page();
        auto* live_toolbar = live_host->toolbar_container();
        auto* registry_host = registry.host(live_id);
        auto live_url = live_host->url();
        auto live_title = live_host->title();
        auto live_generation = model.tab(live_id)->generation;

        // Resolve identity against the actual native views before, during, and
        // after the same-session transfer. The service policy is test-profile
        // scoped and restored below.
        auto& identity_service = source.session().identity_service();
        auto original_identity_configuration = identity_service.configuration();
        auto source_profile_id = "window-transfer-source-profile"_string;
        auto target_profile_id = "window-transfer-target-profile"_string;
        auto tab_profile_id = "window-transfer-tab-profile"_string;
        auto source_user_agent = "Mozilla/5.0 (Window Transfer Source)"_string;
        auto target_user_agent = "Mozilla/5.0 (Window Transfer Target)"_string;
        auto tab_user_agent = "Mozilla/5.0 (Window Transfer Tab Override)"_string;
        auto identity_configuration = original_identity_configuration;
        identity_configuration.profiles.append({
            .id = source_profile_id,
            .label = "Window Transfer Source"_string,
            .group = "Window Transfer Fixture"_string,
            .badge = {},
            .mode = WebView::IdentityProfileMode::Replace,
            .user_agent = source_user_agent,
            .navigator = {},
            .client_hints = {},
            .compatibility_mode = {},
        });
        identity_configuration.profiles.append({
            .id = target_profile_id,
            .label = "Window Transfer Target"_string,
            .group = "Window Transfer Fixture"_string,
            .badge = {},
            .mode = WebView::IdentityProfileMode::Replace,
            .user_agent = target_user_agent,
            .navigator = {},
            .client_hints = {},
            .compatibility_mode = {},
        });
        identity_configuration.profiles.append({
            .id = tab_profile_id,
            .label = "Window Transfer Tab Override"_string,
            .group = "Window Transfer Fixture"_string,
            .badge = {},
            .mode = WebView::IdentityProfileMode::Replace,
            .user_agent = tab_user_agent,
            .navigator = {},
            .client_hints = {},
            .compatibility_mode = {},
        });
        identity_configuration.window_overrides.append({ .context_id = source_window_id, .action = WebView::IdentityPolicyAction::Profile, .profile_id = source_profile_id });
        identity_configuration.window_overrides.append({ .context_id = target.m_logical_window_id, .action = WebView::IdentityPolicyAction::Profile, .profile_id = target_profile_id });
        MUST(identity_service.replace_configuration(move(identity_configuration), identity_service.revision()));
        auto source_view_id = live_host->view().view_id();
        auto target_view_id = target_initial_host->view().view_id();
        auto test_identity_url = URL::Parser::basic_parse("http://127.0.0.1/window-transfer-identity-scope"sv);
        VERIFY(test_identity_url.has_value());
        auto verify_view_identity = [&](u64 view_id, String const& expected_user_agent, WebView::IdentityProvenance expected_provenance) {
            auto resolved = MUST(identity_service.resolve(view_id, test_identity_url.value()));
            VERIFY(resolved.provenance == expected_provenance);
            VERIFY(resolved.snapshot.user_agent == Optional<String> { expected_user_agent });
        };
        verify_view_identity(source_view_id, source_user_agent, WebView::IdentityProvenance::WindowOverride);
        verify_view_identity(target_view_id, target_user_agent, WebView::IdentityProvenance::WindowOverride);
        MUST(identity_service.set_tab_override(source_view_id, WebView::IdentityOverride {
            .context_id = 0,
            .action = WebView::IdentityPolicyAction::Profile,
            .profile_id = tab_profile_id,
        }));
        verify_view_identity(source_view_id, tab_user_agent, WebView::IdentityProvenance::TabOverride);
        MUST(identity_service.set_tab_override(source_view_id, {}));
        verify_view_identity(source_view_id, source_user_agent, WebView::IdentityProvenance::WindowOverride);
        ScopeGuard restore_identity_configuration = [&] {
            (void)identity_service.set_tab_override(source_view_id, {});
            auto restored = identity_service.replace_configuration(move(original_identity_configuration), identity_service.revision());
            VERIFY(!restored.is_error());
        };

        auto live_index_before_invalid_target = source.m_tabs_container->index_of(live_id);
        VERIFY(live_index_before_invalid_target.has_value());
        source.move_tab_to_window(static_cast<int>(live_index_before_invalid_target.value()), target, target.tab_count() + 1);
        VERIFY(model.tab(live_id)->window_id == source_window_id);
        VERIFY(source.tab_host_for_id(live_id) == live_host);
        VERIFY(registry.host(live_id) == registry_host);
        VERIFY(live_host->view().isVisible());
        VERIFY(registry.host_count() == old_hosts);

        // A positive but fabricated BrowserWindow ID is accepted by TabModel
        // for root insertion, so the transfer helper must reject a mismatch
        // between the window and its bound logical widget before preparing the
        // live view.
        auto target_window_id = target.m_logical_window_id;
        target.m_logical_window_id = WebView::SessionWindowId { NumericLimits<i64>::max() };
        auto live_index = source.m_tabs_container->index_of(live_id);
        VERIFY(live_index.has_value());
        source.move_tab_to_window(static_cast<int>(live_index.value()), target, target.tab_count());
        target.m_logical_window_id = target_window_id;
        auto const* live_after_mismatch = model.tab(live_id);
        VERIFY(live_after_mismatch && live_after_mismatch->window_id == source_window_id);
        VERIFY(source.tab_host_for_id(live_id) == live_host);
        VERIFY(&live_host->view().page() == live_page);
        VERIFY(live_host->toolbar_container() == live_toolbar);
        VERIFY(live_host->is_loaded() && live_host->url() == live_url && live_host->title() == live_title);
        VERIFY(registry.host(live_id) == registry_host);
        auto current_after_mismatch = source.m_tabs_container->current_tab_id();
        VERIFY(current_after_mismatch.has_value() && current_after_mismatch.value() == live_id);
        VERIFY(live_host->view().isVisible());
        VERIFY(registry.host_count() == old_hosts);
        VERIFY(model.lifecycle_counts().live_tab_count == old_live_count);

        // Fail the real atomic SessionStore transaction after the BrowserWindow
        // has moved the model and attached the existing live host. The UI must
        // roll the model and host back without replacing or materializing it.
        auto database = MUST(Database::Database::create(Application::profile().paths().data, "Sessions"sv, { .foreign_keys = Database::Database::ForeignKeys::Yes }));
        auto source_snapshot_before_failure = MUST(source.session().session_store->load_tab_model_snapshot(*source.m_session_window_id));
        auto target_snapshot_before_failure = MUST(target.session().session_store->load_tab_model_snapshot(*target.m_session_window_id));
        auto trigger_sql = MUST(String::formatted("CREATE TRIGGER BrowserWindowTransferFailure BEFORE UPDATE OF tab_model_snapshot ON Sessions WHEN NEW.id = {} BEGIN SELECT RAISE(ABORT, 'injected BrowserWindow transfer failure'); END;", *target.m_session_window_id));
        MUST(database->execute_raw(trigger_sql.bytes_as_string_view()));
        choose_existing_window_from_context_menu(source, live_id, target.m_logical_window_id);
        MUST(database->execute_raw("DROP TRIGGER BrowserWindowTransferFailure;"sv));

        auto const* live_after_failed_transfer = model.tab(live_id);
        VERIFY(live_after_failed_transfer && live_after_failed_transfer->window_id == source_window_id);
        VERIFY(source.tab_host_for_id(live_id) == live_host);
        VERIFY(source.m_tabs_container->page_for_id(live_id) == live_host);
        VERIFY(!target.m_tabs_container->page_for_id(live_id));
        VERIFY(&live_host->view().page() == live_page);
        VERIFY(live_host->toolbar_container() == live_toolbar);
        VERIFY(live_host->is_loaded() && live_host->url() == live_url && live_host->title() == live_title);
        VERIFY(registry.host(live_id) == registry_host);
        VERIFY(registry.host_count() == old_hosts);
        VERIFY(model.lifecycle_counts().live_tab_count == old_live_count);
        VERIFY(model.active_tab(source_window_id) == Optional<WebView::SessionTabId> { live_id });
        VERIFY(model.active_tab(target.m_logical_window_id) == old_target_active);
        VERIFY(MUST(source.session().session_store->load_tab_model_snapshot(*source.m_session_window_id)) == source_snapshot_before_failure);
        VERIFY(MUST(target.session().session_store->load_tab_model_snapshot(*target.m_session_window_id)) == target_snapshot_before_failure);
        verify_view_identity(source_view_id, source_user_agent, WebView::IdentityProvenance::WindowOverride);
        verify_view_identity(target_view_id, target_user_agent, WebView::IdentityProvenance::WindowOverride);

        MUST(identity_service.set_tab_override(source_view_id, WebView::IdentityOverride {
            .context_id = 0,
            .action = WebView::IdentityPolicyAction::Profile,
            .profile_id = tab_profile_id,
        }));
        choose_existing_window_from_context_menu(source, live_id, target.m_logical_window_id);
        auto const* moved_live = model.tab(live_id);
        VERIFY(moved_live && moved_live->window_id == target.m_logical_window_id);
        VERIFY(moved_live->generation == live_generation);
        VERIFY(target.tab_host_for_id(live_id) == live_host);
        VERIFY(&live_host->view().page() == live_page);
        VERIFY(live_host->toolbar_container() == live_toolbar);
        VERIFY(live_host->is_loaded() && live_host->url() == live_url && live_host->title() == live_title);
        VERIFY(registry.host(live_id) == registry_host);
        verify_view_identity(source_view_id, tab_user_agent, WebView::IdentityProvenance::TabOverride);
        MUST(identity_service.set_tab_override(source_view_id, {}));
        verify_view_identity(source_view_id, target_user_agent, WebView::IdentityProvenance::WindowOverride);
        VERIFY(target.tab_host_for_id(target_tab_id) == target_initial_host);
        VERIFY(model.active_tab(target.m_logical_window_id) == live_id);
        auto target_root_children = model.children(target.m_logical_window_id);
        VERIFY(target_root_children.size() == 3);
        VERIFY(target_root_children[0] == WebView::ModelItemId::stack(target_stack_id.value()));
        VERIFY(target_root_children[1] == WebView::ModelItemId::tab(dormant_id.value()));
        VERIFY(target_root_children[2] == WebView::ModelItemId::tab(live_id));
        auto source_active_after_move = model.active_tab(source_window_id);
        VERIFY(source_active_after_move.has_value() && source_active_after_move.value() != live_id);
        // The source window must keep a current page. Selecting the next
        // dormant survivor materializes exactly that one replacement host;
        // this is an expected activation effect of moving its active tab.
        auto* source_replacement = source.tab_host_for_id(source_active_after_move.value());
        VERIFY(source_replacement && source_replacement->is_loaded());
        auto const* source_replacement_record = model.tab(source_active_after_move.value());
        VERIFY(source_replacement_record && source_replacement_record->lifecycle == WebView::TabLifecycle::Live);
        VERIFY(registry.host_count() == old_hosts + 1);
        VERIFY(model.lifecycle_counts().live_tab_count == old_live_count + 1);
        auto hosts_after_active_transfer = registry.host_count();
        auto live_after_active_transfer = model.lifecycle_counts().live_tab_count;

        auto active_after_transfer = model.active_tab(target.m_logical_window_id);
        auto hosts_before_moved_tab_bookmark_action = registry.host_count();
        auto live_before_moved_tab_bookmark_action = model.lifecycle_counts().live_tab_count;
        auto revision_before_moved_tab_bookmark_action = model.revision();
        application.set_active_window(source);
        VERIFY(activate_bookmark_folder_action(target, moved_tab_folder_id, WebView::BookmarkFolderStackOpenMode::Background, &source));
        VERIFY(moved_tab_folder_action == find_folder_menu_action(*moved_tab_folder_menu, qstring_from_ak_string(moved_tab_folder_id), QStringLiteral("Open Folder as Stack in Background"), moved_folder_action_menu));
        VERIFY(model.revision() == revision_before_moved_tab_bookmark_action + 1);
        VERIFY(stack_named(model, target.m_logical_window_id, "Moved Tab Bookmark Origin"sv).has_value());
        VERIFY(!stack_named(model, source_window_id, "Moved Tab Bookmark Origin"sv).has_value());
        VERIFY(model.active_tab(target.m_logical_window_id) == active_after_transfer);
        VERIFY(registry.host_count() == hosts_before_moved_tab_bookmark_action);
        VERIFY(model.lifecycle_counts().live_tab_count == live_before_moved_tab_bookmark_action);
        auto moved_folder_stack = stack_named(model, target.m_logical_window_id, "Moved Tab Bookmark Origin"sv);
        VERIFY(moved_folder_stack.has_value());
        MUST(model.ungroup_stack(moved_folder_stack.value()));
        VERIFY(!stack_named(model, target.m_logical_window_id, "Moved Tab Bookmark Origin"sv).has_value());

        auto dormant_index = source.m_tabs_container->index_of(spare_id.value());
        VERIFY(dormant_index.has_value());
        VERIFY(!source.m_tabs_container->index_of(live_id).has_value());
        source.move_tab_to_window(static_cast<int>(dormant_index.value()), private_window, 0);
        VERIFY(model.tab(spare_id.value())->window_id == source_window_id);
        VERIFY(registry.host_count() == hosts_after_active_transfer);
        VERIFY(model.lifecycle_counts().live_tab_count == live_after_active_transfer);

        Vector<URL::URL> stale_target_initial_urls { URL::about_blank() };
        auto& stale_target = application.new_window(stale_target_initial_urls, application.configuration_for_new_window(), BrowserWindow::IsPopupWindow::No, WebView::IsPrivate::No, nullptr, {}, ShowWindow::Yes);
        QPointer<BrowserWindow> stale_target_guard(&stale_target);
        application.set_active_window(source);
        choose_existing_window_from_context_menu(source, spare_id.value(), stale_target.m_logical_window_id, [&] {
            delete stale_target_guard.data();
            VERIFY(!stale_target_guard);
        });
        VERIFY(model.tab(spare_id.value())->window_id == source_window_id);
        VERIFY(registry.host_count() == hosts_after_active_transfer);
        VERIFY(model.lifecycle_counts().live_tab_count == live_after_active_transfer);

        source.flush_tab_model_snapshot();
        target.flush_tab_model_snapshot();
        auto source_snapshot = stored_snapshot(source);
        auto target_snapshot = stored_snapshot(target);
        VERIFY(source_snapshot.has_value() && target_snapshot.has_value());
        auto snapshot_has_tab = [](WebView::TabModelSnapshot const& snapshot, WebView::SessionTabId id) {
            for (auto const& tab : snapshot.tabs) {
                if (tab.record.id == id)
                    return true;
            }
            return false;
        };
        VERIFY(!snapshot_has_tab(*source_snapshot, dormant_id.value()));
        VERIFY(!snapshot_has_tab(*source_snapshot, live_id));
        VERIFY(snapshot_has_tab(*target_snapshot, dormant_id.value()));
        VERIFY(snapshot_has_tab(*target_snapshot, live_id));
        VERIFY(snapshot_has_tab(*source_snapshot, spare_id.value()));

        delete &private_window;
        delete &target;
    }

    static void verify_native_window_drag_transfer(BrowserWindow& source, bool preserve_target_for_restart = false)
    {
        log_harness_stage("checking browser-owned native drag ticket and transfer route");
        auto& application = Application::the();
        auto database = MUST(Database::Database::create(Application::profile().paths().data, "Sessions"sv, { .foreign_keys = Database::Database::ForeignKeys::Yes }));
        auto& model = source.session().tab_model();
        auto& source_registry = source.session().tab_host_registry();
        auto source_window_id = source.m_logical_window_id;
        auto close_test_window = [&](BrowserWindow& window) {
            VERIFY(window.m_session_window_id.has_value());
            window.flush_tab_model_snapshot();
            window.m_tab_model_snapshot_writes_closed = true;
            MUST(window.session().session_store->window_closing({
                .window_id = window.m_session_window_id.value(),
                .active_tab_index = static_cast<i64>(max(window.current_tab_index(), 0)),
                .closed_at = UnixDateTime::now(),
            }));
            delete &window;
        };

        Vector<URL::URL> target_urls { URL::about_blank() };
        auto& target = application.new_window(target_urls, application.configuration_for_new_window(), BrowserWindow::IsPopupWindow::No, WebView::IsPrivate::No, nullptr, {}, ShowWindow::Yes);
        Vector<URL::URL> private_urls { URL::about_blank() };
        auto& private_target = application.new_window(private_urls, application.configuration_for_new_window(), BrowserWindow::IsPopupWindow::No, WebView::IsPrivate::Yes, nullptr, {}, ShowWindow::Yes);
        VERIFY(&target.session() == &source.session());
        VERIFY(&private_target.session() != &source.session());
        Vector<URL::URL> secondary_urls { URL::about_blank() };
        auto& secondary_target = application.new_window(secondary_urls, application.configuration_for_new_window(), BrowserWindow::IsPopupWindow::No, WebView::IsPrivate::No, nullptr, {}, ShowWindow::Yes);
        VERIFY(&secondary_target.session() == &source.session());
        auto secondary_target_id = secondary_target.current_tab()->logical_tab_id();
        auto secondary_stack_id = secondary_target.unused_stack_id();
        VERIFY(secondary_stack_id.has_value());
        MUST(model.create_stack({ .id = secondary_stack_id.value(), .window_id = secondary_target.m_logical_window_id, .name = "Native drag secondary target stack"_string }));
        MUST(model.move_items({ WebView::ModelItemId::tab(secondary_target_id) }, secondary_target.m_logical_window_id, secondary_stack_id.value(), 0, true));
        secondary_target.m_tabs_container->tab_strip().set_current_tab(secondary_target_id);
        auto& secondary_view = secondary_target.m_tabs_container->tab_strip().secondary_strip();
        VERIFY(secondary_view.isVisible());

        auto create_dormant_root = [&](String title) {
            auto id = source.create_logical_tab_record(URL::about_blank(), move(title), false, false);
            VERIFY(id.has_value());
            auto const* record = model.tab(id.value());
            VERIFY(record && record->window_id == source_window_id && !record->parent_stack.has_value() && !record->pinned);
            VERIFY(record->lifecycle == WebView::TabLifecycle::Dormant);
            VERIFY(!source_registry.host(id.value()));
            return id.value();
        };
        auto dormant_id = create_dormant_root("Native drag dormant source"_string);
        auto foreign_rejection_id = create_dormant_root("Native drag private rejection"_string);
        auto stale_target_id = create_dormant_root("Native drag stale target"_string);
        auto nested_id = create_dormant_root("Native drag nested source"_string);

        auto nested_stack_id = source.unused_stack_id();
        VERIFY(nested_stack_id.has_value());
        MUST(model.create_stack({ .id = nested_stack_id.value(), .window_id = source_window_id, .name = "Native drag nested source stack"_string }));
        MUST(model.move_items({ WebView::ModelItemId::tab(nested_id) }, source_window_id, nested_stack_id.value(), 0, true));

        auto& source_view = source.m_tabs_container->tab_strip().primary_strip();
        auto& target_strip = target.m_tabs_container->tab_strip();
        auto& target_view = target_strip.primary_strip();
        auto target_initial_id = target.m_tabs_container->current_tab_id();
        VERIFY(target_initial_id.has_value());
        auto* target_initial_host = target.tab_host_for_id(target_initial_id.value());
        VERIFY(target_initial_host && target_initial_host->is_loaded());
        auto target_initial_page = &target_initial_host->view().page();
        auto target_active_before = model.active_tab(target.m_logical_window_id);
        auto source_active_before = model.active_tab(source_window_id);
        VERIFY(source_active_before.has_value());
        auto hosts_before_dormant = source_registry.host_count();
        auto live_before_dormant = model.lifecycle_counts().live_tab_count;
        auto target_drop_point = [&] {
            auto rectangle = target_view.item_rect_global(WebView::ModelItemId::tab(target_initial_id.value()));
            VERIFY(rectangle.has_value());
            return rectangle->center();
        };
        auto dispatch_ticket = [&](TabStripView& receiving_view, TabStripView& actual_source_view, StringView nonce, WebView::SessionTabId target_tab) {
            return TabStripViewTestAccess::dispatch(receiving_view, &actual_source_view, nonce, target_drop_point(), WebView::ModelItemId::tab(target_tab));
        };
        auto issue = [&](TabStripView& view, WebView::ModelItemId item) {
            return TabStripViewTestAccess::issue(view, item);
        };

        auto nested_ticket = issue(source_view, WebView::ModelItemId::tab(nested_id));
        VERIFY(!nested_ticket.has_value());
        VERIFY(model.tab(nested_id)->parent_stack == Optional<WebView::StackId> { nested_stack_id.value() });

        auto foreign_ticket = issue(source_view, WebView::ModelItemId::tab(foreign_rejection_id));
        VERIFY(foreign_ticket.has_value());
        auto& private_view = private_target.m_tabs_container->tab_strip().primary_strip();
        auto private_target_id = private_target.m_tabs_container->current_tab_id();
        VERIFY(private_target_id.has_value());
        auto private_rectangle = private_view.item_rect_global(WebView::ModelItemId::tab(private_target_id.value()));
        VERIFY(private_rectangle.has_value());
        auto private_drop_accepted = TabStripViewTestAccess::dispatch(private_view, &source_view, foreign_ticket->bytes_as_string_view(), private_rectangle->center(), WebView::ModelItemId::tab(private_target_id.value()));
        VERIFY(!private_drop_accepted);
        VERIFY(model.tab(foreign_rejection_id)->window_id == source_window_id);
        TabWindowDragRegistry::the().cancel({ foreign_ticket.value() });

        auto stale_ticket = issue(source_view, WebView::ModelItemId::tab(stale_target_id));
        VERIFY(stale_ticket.has_value());
        auto real_target_window_id = target.m_logical_window_id;
        target.m_logical_window_id = WebView::SessionWindowId { NumericLimits<i64>::max() };
        auto stale_drop_accepted = dispatch_ticket(target_view, source_view, stale_ticket->bytes_as_string_view(), target_initial_id.value());
        target.m_logical_window_id = real_target_window_id;
        VERIFY(!stale_drop_accepted);
        VERIFY(model.tab(stale_target_id)->window_id == source_window_id);
        VERIFY(TabWindowDragRegistry::the().pending_count() == 0u);

        auto secondary_drop_ticket = issue(source_view, WebView::ModelItemId::tab(stale_target_id));
        VERIFY(secondary_drop_ticket.has_value());
        auto secondary_rectangle = secondary_view.item_rect_global(WebView::ModelItemId::tab(secondary_target_id));
        VERIFY(secondary_rectangle.has_value());
        auto secondary_drop_accepted = TabStripViewTestAccess::dispatch(secondary_view, &source_view, secondary_drop_ticket->bytes_as_string_view(), secondary_rectangle->center(), WebView::ModelItemId::tab(secondary_target_id));
        VERIFY(!secondary_drop_accepted);
        VERIFY(model.tab(stale_target_id)->window_id == source_window_id);
        VERIFY(TabWindowDragRegistry::the().pending_count() == 0u);

        auto dormant_ticket = issue(source_view, WebView::ModelItemId::tab(dormant_id));
        VERIFY(dormant_ticket.has_value());
        VERIFY(dispatch_ticket(target_view, source_view, dormant_ticket->bytes_as_string_view(), target_initial_id.value()));
        auto const* moved_dormant = model.tab(dormant_id);
        VERIFY(moved_dormant && moved_dormant->window_id == target.m_logical_window_id);
        VERIFY(moved_dormant->lifecycle == WebView::TabLifecycle::Dormant);
        VERIFY(!source_registry.host(dormant_id));
        VERIFY(!target.tab_host_for_id(dormant_id));
        VERIFY(source_registry.host_count() == hosts_before_dormant);
        VERIFY(model.lifecycle_counts().live_tab_count == live_before_dormant);
        VERIFY(model.active_tab(source_window_id) == source_active_before);
        VERIFY(model.active_tab(target.m_logical_window_id) == target_active_before);
        VERIFY(target.tab_host_for_id(target_initial_id.value()) == target_initial_host);
        VERIFY(&target_initial_host->view().page() == target_initial_page);

        // An owner that disappears after ticket issuance cannot move its tab, even
        // when another in-process TabStripView presents the stale MIME nonce.
        Vector<URL::URL> stale_source_urls { URL::about_blank() };
        auto& stale_source = application.new_window(stale_source_urls, application.configuration_for_new_window(), BrowserWindow::IsPopupWindow::No, WebView::IsPrivate::No, nullptr, {}, ShowWindow::Yes);
        QPointer<BrowserWindow> stale_source_guard(&stale_source);
        auto stale_source_id = stale_source.current_tab()->logical_tab_id();
        auto stale_source_ticket = issue(stale_source.m_tabs_container->tab_strip().primary_strip(), WebView::ModelItemId::tab(stale_source_id));
        VERIFY(stale_source_ticket.has_value());
        close_test_window(*stale_source_guard);
        VERIFY(!stale_source_guard);
        auto target_children_before_stale_owner = model.children(target.m_logical_window_id);
        auto stale_owner_drop_accepted = TabStripViewTestAccess::dispatch(target_view, &target_view, stale_source_ticket->bytes_as_string_view(), target_drop_point(), WebView::ModelItemId::tab(target_initial_id.value()));
        VERIFY(!stale_owner_drop_accepted);
        VERIFY(model.children(target.m_logical_window_id) == target_children_before_stale_owner);
        VERIFY(!model.tab(stale_source_id));

        // A closed destination has no live receiving view or bound logical window.
        // The source ticket is canceled by the harness because no drop can arrive.
        Vector<URL::URL> closed_target_urls { URL::about_blank() };
        auto& closed_target = application.new_window(closed_target_urls, application.configuration_for_new_window(), BrowserWindow::IsPopupWindow::No, WebView::IsPrivate::No, nullptr, {}, ShowWindow::Yes);
        QPointer<BrowserWindow> closed_target_guard(&closed_target);
        auto closed_target_ticket = issue(source_view, WebView::ModelItemId::tab(stale_target_id));
        VERIFY(closed_target_ticket.has_value());
        auto source_window_before_closed_target = model.tab(stale_target_id)->window_id;
        close_test_window(*closed_target_guard);
        VERIFY(!closed_target_guard);
        VERIFY(model.tab(stale_target_id)->window_id == source_window_before_closed_target);
        TabWindowDragRegistry::the().cancel({ closed_target_ticket.value() });

        auto live_tab = source.current_tab();
        VERIFY(live_tab && live_tab->is_loaded());
        auto live_id = live_tab->logical_tab_id();
        auto* live_page = &live_tab->view().page();
        auto live_ticket = issue(source_view, WebView::ModelItemId::tab(live_id));
        VERIFY(live_ticket.has_value());
        auto host_count_before_live = source_registry.host_count();
        auto live_count_before_live = model.lifecycle_counts().live_tab_count;
        VERIFY(dispatch_ticket(target_view, source_view, live_ticket->bytes_as_string_view(), target_initial_id.value()));
        auto const* moved_live = model.tab(live_id);
        VERIFY(moved_live && moved_live->window_id == target.m_logical_window_id && moved_live->lifecycle == WebView::TabLifecycle::Live);
        VERIFY(target.tab_host_for_id(live_id) == live_tab);
        VERIFY(&live_tab->view().page() == live_page);
        VERIFY(model.active_tab(target.m_logical_window_id) == live_id);
        VERIFY(source_registry.host_count() == host_count_before_live + 1);
        VERIFY(model.lifecycle_counts().live_tab_count == live_count_before_live + 1);
        auto target_children = model.children(target.m_logical_window_id);
        VERIFY(target_children.last() == WebView::ModelItemId::tab(live_id));
        VERIFY(target_children[target_children.size() - 2] == WebView::ModelItemId::tab(dormant_id));

        // Move a nested root stack containing both a dormant leaf and a live,
        // non-active leaf. A failed snapshot write must restore the whole tree
        // and the same live host; retry then commits one subtree move.
        auto original_source_active = model.active_tab(source_window_id);
        VERIFY(original_source_active.has_value());
        auto stack_live_id = create_dormant_root("Native drag stack live descendant"_string);
        auto stack_live_index = source.m_tabs_container->index_of(stack_live_id);
        VERIFY(stack_live_index.has_value());
        source.activate_tab(static_cast<int>(stack_live_index.value()));
        auto* stack_live_tab = source.tab_host_for_id(stack_live_id);
        VERIFY(stack_live_tab && stack_live_tab->is_loaded());
        auto* stack_live_page = &stack_live_tab->view().page();
        auto source_current_id = source.current_tab()->logical_tab_id();
        VERIFY(source_current_id == stack_live_id);
        for (int index = 0; index < source.tab_count(); ++index) {
            auto candidate = source.tab_id_at_index(index);
            if (candidate == original_source_active) {
                source.activate_tab(index);
                break;
            }
        }
        VERIFY(source.current_tab() && source.current_tab()->logical_tab_id() == original_source_active.value());
        auto stack_dormant_direct_id = create_dormant_root("Native drag stack direct dormant descendant"_string);
        auto stack_dormant_nested_id = create_dormant_root("Native drag stack nested dormant descendant"_string);
        auto outer_stack_id = source.unused_stack_id();
        VERIFY(outer_stack_id.has_value());
        MUST(model.create_stack({ .id = outer_stack_id.value(), .window_id = source_window_id, .name = "Native drag moved root stack"_string }));
        auto inner_stack_id = source.unused_stack_id();
        VERIFY(inner_stack_id.has_value());
        MUST(model.create_stack({ .id = inner_stack_id.value(), .window_id = source_window_id, .parent_stack = outer_stack_id.value(), .name = "Native drag nested moved stack"_string }));
        MUST(model.move_items({ WebView::ModelItemId::tab(stack_dormant_direct_id), WebView::ModelItemId::stack(inner_stack_id.value()) }, source_window_id, outer_stack_id.value(), 0, true));
        MUST(model.move_items({ WebView::ModelItemId::tab(stack_live_id), WebView::ModelItemId::tab(stack_dormant_nested_id) }, source_window_id, inner_stack_id.value(), 0, true));
        auto expected_outer_children = model.children(source_window_id, outer_stack_id.value());
        auto expected_inner_children = model.children(source_window_id, inner_stack_id.value());
        VERIFY(expected_outer_children == Vector<WebView::ModelItemId>({ WebView::ModelItemId::tab(stack_dormant_direct_id), WebView::ModelItemId::stack(inner_stack_id.value()) }));
        VERIFY(expected_inner_children == Vector<WebView::ModelItemId>({ WebView::ModelItemId::tab(stack_live_id), WebView::ModelItemId::tab(stack_dormant_nested_id) }));
        VERIFY(!source_registry.host(stack_dormant_direct_id));
        VERIFY(!source_registry.host(stack_dormant_nested_id));
        auto stack_hosts_before = source_registry.host_count();
        auto stack_live_count_before = model.lifecycle_counts().live_tab_count;
        auto stack_source_active_before = model.active_tab(source_window_id);
        auto stack_target_active_before = model.active_tab(target.m_logical_window_id);
        auto stack_source_snapshot_before = MUST(source.session().session_store->load_tab_model_snapshot(*source.m_session_window_id));
        auto stack_target_snapshot_before = MUST(target.session().session_store->load_tab_model_snapshot(*target.m_session_window_id));
        auto stack_failure_trigger = MUST(String::formatted("CREATE TRIGGER BrowserWindowStackTransferFailure BEFORE UPDATE OF tab_model_snapshot ON Sessions WHEN NEW.id = {} BEGIN SELECT RAISE(ABORT, 'injected BrowserWindow stack transfer failure'); END;", *target.m_session_window_id));
        MUST(database->execute_raw(stack_failure_trigger.bytes_as_string_view()));
        auto stack_ticket = issue(source_view, WebView::ModelItemId::stack(outer_stack_id.value()));
        VERIFY(stack_ticket.has_value());
        auto failed_stack_drop = dispatch_ticket(target_view, source_view, stack_ticket->bytes_as_string_view(), target_initial_id.value());
        MUST(database->execute_raw("DROP TRIGGER BrowserWindowStackTransferFailure;"sv));
        VERIFY(!failed_stack_drop);
        auto const* stack_after_failure = model.stack(outer_stack_id.value());
        VERIFY(stack_after_failure && stack_after_failure->window_id == source_window_id && !stack_after_failure->parent_stack.has_value());
        VERIFY(model.children(source_window_id, outer_stack_id.value()) == expected_outer_children);
        VERIFY(model.children(source_window_id, inner_stack_id.value()) == expected_inner_children);
        VERIFY(source.m_tabs_container->page_for_id(stack_live_id) == stack_live_tab);
        VERIFY(!target.m_tabs_container->page_for_id(stack_live_id));
        VERIFY(source_registry.host(stack_live_id) && source.tab_host_for_id(stack_live_id) == stack_live_tab);
        VERIFY(&stack_live_tab->view().page() == stack_live_page);
        VERIFY(!source_registry.host(stack_dormant_direct_id) && !source_registry.host(stack_dormant_nested_id));
        VERIFY(source_registry.host_count() == stack_hosts_before);
        VERIFY(model.lifecycle_counts().live_tab_count == stack_live_count_before);
        VERIFY(model.active_tab(source_window_id) == stack_source_active_before);
        VERIFY(model.active_tab(target.m_logical_window_id) == stack_target_active_before);
        VERIFY(MUST(source.session().session_store->load_tab_model_snapshot(*source.m_session_window_id)) == stack_source_snapshot_before);
        VERIFY(MUST(target.session().session_store->load_tab_model_snapshot(*target.m_session_window_id)) == stack_target_snapshot_before);

        auto retry_stack_ticket = issue(source_view, WebView::ModelItemId::stack(outer_stack_id.value()));
        VERIFY(retry_stack_ticket.has_value());
        VERIFY(dispatch_ticket(target_view, source_view, retry_stack_ticket->bytes_as_string_view(), target_initial_id.value()));
        auto const* moved_stack = model.stack(outer_stack_id.value());
        VERIFY(moved_stack && moved_stack->window_id == target.m_logical_window_id && !moved_stack->parent_stack.has_value());
        VERIFY(model.children(target.m_logical_window_id, outer_stack_id.value()) == expected_outer_children);
        VERIFY(model.children(target.m_logical_window_id, inner_stack_id.value()) == expected_inner_children);
        VERIFY(source.m_tabs_container->page_for_id(stack_live_id) == nullptr);
        VERIFY(target.m_tabs_container->page_for_id(stack_live_id) == stack_live_tab);
        VERIFY(source_registry.host(stack_live_id) && target.tab_host_for_id(stack_live_id) == stack_live_tab);
        VERIFY(&stack_live_tab->view().page() == stack_live_page);
        VERIFY(model.tab(stack_live_id)->lifecycle == WebView::TabLifecycle::Live);
        VERIFY(model.tab(stack_dormant_direct_id)->lifecycle == WebView::TabLifecycle::Dormant);
        VERIFY(model.tab(stack_dormant_nested_id)->lifecycle == WebView::TabLifecycle::Dormant);
        VERIFY(!source_registry.host(stack_dormant_direct_id) && !source_registry.host(stack_dormant_nested_id));
        VERIFY(!source.m_tabs_container->page_for_id(stack_dormant_direct_id) && !target.m_tabs_container->page_for_id(stack_dormant_direct_id));
        VERIFY(!source.m_tabs_container->page_for_id(stack_dormant_nested_id) && !target.m_tabs_container->page_for_id(stack_dormant_nested_id));
        VERIFY(source_registry.host_count() == stack_hosts_before);
        VERIFY(model.lifecycle_counts().live_tab_count == stack_live_count_before);
        VERIFY(model.active_tab(source_window_id) == stack_source_active_before);
        VERIFY(model.active_tab(target.m_logical_window_id) == stack_target_active_before);
        auto target_roots_after_stack = model.children(target.m_logical_window_id);
        VERIFY(target_roots_after_stack.last() == WebView::ModelItemId::stack(outer_stack_id.value()));
        auto saved_target = MUST(source.session().session_store->load_tab_model_snapshot(*target.m_session_window_id));
        VERIFY(saved_target.has_value());
        auto decoded_target = MUST(WebView::TabModelSnapshot::decode(saved_target->bytes_as_string_view()));
        VERIFY(decoded_target.root_children.last() == WebView::ModelItemId::stack(outer_stack_id.value()));
        auto inner_record = decoded_target.stacks.find_if([&](auto const& record) { return record.stack.id == inner_stack_id.value(); });
        VERIFY(inner_record != decoded_target.stacks.end());

        if (preserve_target_for_restart) {
            auto marker_path = root_stack_transfer_restart_marker_path();
            VERIFY(!marker_path.isEmpty());
            source.flush_tab_model_snapshot();
            target.flush_tab_model_snapshot();
            auto source_selected = model.selected_tab(source_window_id);
            auto target_selected = model.selected_tab(target.m_logical_window_id);
            VERIFY(source_selected.has_value() && target_selected.has_value());
            std::ofstream marker(marker_path.toStdString(), std::ios::out | std::ios::trunc);
            VERIFY(marker.is_open());
            marker << source_window_id << ' ' << target.m_logical_window_id << ' '
                   << outer_stack_id->value << ' ' << inner_stack_id->value << ' '
                   << stack_dormant_direct_id << ' ' << stack_live_id << ' ' << stack_dormant_nested_id << ' '
                   << stack_source_active_before.value() << ' ' << stack_target_active_before.value() << ' '
                   << source_selected.value() << ' ' << target_selected.value() << ' '
                   << target_initial_id.value() << '\n';
            marker.flush();
            VERIFY(marker.good());
        }

        delete &private_target;
        close_test_window(secondary_target);
        if (!preserve_target_for_restart)
            close_test_window(target);
    }

    static void verify_root_stack_transfer_after_restart(BrowserWindow& frontmost_window)
    {
        auto marker_path = root_stack_transfer_restart_marker_path();
        VERIFY(!marker_path.isEmpty());
        std::ifstream marker(marker_path.toStdString());
        VERIFY(marker.is_open());
        i64 source_window_value = 0;
        i64 target_window_value = 0;
        i64 outer_stack_value = 0;
        i64 inner_stack_value = 0;
        i64 direct_dormant_value = 0;
        i64 formerly_live_value = 0;
        i64 nested_dormant_value = 0;
        i64 source_active_value = 0;
        i64 target_active_value = 0;
        i64 source_selected_value = 0;
        i64 target_selected_value = 0;
        i64 target_initial_value = 0;
        marker >> source_window_value >> target_window_value >> outer_stack_value >> inner_stack_value
               >> direct_dormant_value >> formerly_live_value >> nested_dormant_value
               >> source_active_value >> target_active_value >> source_selected_value >> target_selected_value >> target_initial_value;
        VERIFY(static_cast<bool>(marker));
        VERIFY(source_window_value > 0 && target_window_value > 0 && source_window_value != target_window_value);
        VERIFY(outer_stack_value > 0 && inner_stack_value > 0 && direct_dormant_value > 0 && formerly_live_value > 0 && nested_dormant_value > 0);
        VERIFY(source_active_value > 0 && target_active_value > 0 && source_selected_value > 0 && target_selected_value > 0 && target_initial_value > 0);

        auto& model = frontmost_window.session().tab_model();
        auto source_window_id = WebView::SessionWindowId { source_window_value };
        auto target_window_id = WebView::SessionWindowId { target_window_value };
        BrowserWindow* restored_source = nullptr;
        BrowserWindow* restored_target = nullptr;
        size_t restored_window_count = 0;
        for (auto* widget : QApplication::topLevelWidgets()) {
            auto* candidate = qobject_cast<BrowserWindow*>(widget);
            if (!candidate || &candidate->session() != &frontmost_window.session())
                continue;
            ++restored_window_count;
            if (candidate->m_logical_window_id == source_window_id)
                restored_source = candidate;
            if (candidate->m_logical_window_id == target_window_id)
                restored_target = candidate;
        }
        VERIFY(restored_window_count == 2);
        VERIFY(restored_source && restored_target);

        auto outer_stack_id = WebView::StackId { outer_stack_value };
        auto inner_stack_id = WebView::StackId { inner_stack_value };
        auto direct_dormant_id = WebView::SessionTabId { direct_dormant_value };
        auto formerly_live_id = WebView::SessionTabId { formerly_live_value };
        auto nested_dormant_id = WebView::SessionTabId { nested_dormant_value };
        auto source_active_id = WebView::SessionTabId { source_active_value };
        auto target_active_id = WebView::SessionTabId { target_active_value };
        auto source_selected_id = WebView::SessionTabId { source_selected_value };
        auto target_selected_id = WebView::SessionTabId { target_selected_value };
        auto target_initial_id = WebView::SessionTabId { target_initial_value };
        auto const* outer = model.stack(outer_stack_id);
        auto const* inner = model.stack(inner_stack_id);
        VERIFY(outer && outer->window_id == target_window_id && !outer->parent_stack.has_value());
        VERIFY(inner && inner->window_id == target_window_id && inner->parent_stack == outer_stack_id);
        VERIFY(model.children(target_window_id, outer_stack_id) == (Vector<WebView::ModelItemId> {
            WebView::ModelItemId::tab(direct_dormant_id),
            WebView::ModelItemId::stack(inner_stack_id),
        }));
        VERIFY(model.children(target_window_id, inner_stack_id) == (Vector<WebView::ModelItemId> {
            WebView::ModelItemId::tab(formerly_live_id),
            WebView::ModelItemId::tab(nested_dormant_id),
        }));
        auto target_roots = model.children(target_window_id);
        VERIFY(target_roots.last() == WebView::ModelItemId::stack(outer_stack_id));
        VERIFY(!model.stack(outer_stack_id)->parent_stack.has_value());
        for (auto id : { direct_dormant_id, formerly_live_id, nested_dormant_id }) {
            auto const* tab = model.tab(id);
            VERIFY(tab && tab->window_id == target_window_id && !tab->pinned);
            VERIFY(tab->lifecycle == WebView::TabLifecycle::Dormant);
            VERIFY(!restored_source->m_tabs_container->page_for_id(id));
            VERIFY(!restored_target->m_tabs_container->page_for_id(id));
            VERIFY(!frontmost_window.session().tab_host_registry().host(id));
        }
        VERIFY(model.active_tab(source_window_id) == Optional<WebView::SessionTabId> { source_active_id });
        VERIFY(model.selected_tab(source_window_id) == Optional<WebView::SessionTabId> { source_selected_id });
        VERIFY(model.active_tab(target_window_id) == Optional<WebView::SessionTabId> { target_active_id });
        VERIFY(model.selected_tab(target_window_id) == Optional<WebView::SessionTabId> { target_selected_id });
        VERIFY(model.tab(source_active_id) && model.tab(source_active_id)->window_id == source_window_id);
        VERIFY(model.tab(source_selected_id) && model.tab(source_selected_id)->window_id == source_window_id);
        VERIFY(model.tab(target_active_id) && model.tab(target_active_id)->window_id == target_window_id);
        VERIFY(model.tab(target_selected_id) && model.tab(target_selected_id)->window_id == target_window_id);
        VERIFY(model.tab(target_initial_id) && model.tab(target_initial_id)->window_id == target_window_id);
        // Moving the seeded about:newtab dashboard leaves its first HTTP sibling
        // (/tabs/1) active in the source; the target keeps the moved dashboard.
        // That is the only fixture URL allowed to generate a /tabs/ request.
        VERIFY(model.tab(source_active_id)->url.scheme() == "http"sv);
        VERIFY(model.tab(source_active_id)->url.serialize_path() == "/tabs/1"sv);
        VERIFY(model.tab(target_active_id)->url.scheme() == "about"sv);
        VERIFY(restored_source->current_tab() && restored_source->current_tab()->logical_tab_id() == source_active_id);
        VERIFY(restored_target->current_tab() && restored_target->current_tab()->logical_tab_id() == target_active_id);
        VERIFY(restored_source->tab_host_for_id(source_active_id) && restored_source->tab_host_for_id(source_active_id)->is_loaded());
        VERIFY(restored_target->tab_host_for_id(target_active_id) && restored_target->tab_host_for_id(target_active_id)->is_loaded());
        VERIFY(frontmost_window.session().tab_host_registry().host_count() == 2);
    }

    static void verify_root_stack_transfer_scale(BrowserWindow& source)
    {
        constexpr size_t expected_leaf_count = 3'000;
        auto& application = Application::the();
        auto& model = source.session().tab_model();
        auto& registry = source.session().tab_host_registry();
        auto source_window_id = source.m_logical_window_id;
        auto source_roots_before = model.children(source_window_id);
        VERIFY(source_roots_before.size() == 2);
        auto dashboard_id = source.current_tab()->logical_tab_id();
        VERIFY(model.active_tab(source_window_id) == Optional<WebView::SessionTabId> { dashboard_id });
        VERIFY(model.tab(dashboard_id)->url == URL::Parser::basic_parse("about:newtab"sv).release_value());

        Optional<WebView::StackId> root_stack_id;
        for (auto item : source_roots_before) {
            if (item.kind == WebView::ModelItemId::Kind::Stack)
                root_stack_id = WebView::StackId { item.value };
        }
        VERIFY(root_stack_id.has_value());
        auto const* root_record = model.stack(root_stack_id.value());
        VERIFY(root_record && root_record->window_id == source_window_id && !root_record->parent_stack.has_value());
        auto root_children_before = model.children(source_window_id, root_stack_id.value());
        VERIFY(!root_children_before.is_empty());
        Optional<WebView::StackId> nested_stack_id;
        for (auto item : root_children_before) {
            if (item.kind == WebView::ModelItemId::Kind::Stack)
                nested_stack_id = WebView::StackId { item.value };
        }
        VERIFY(nested_stack_id.has_value());
        auto const* nested_record = model.stack(nested_stack_id.value());
        VERIFY(nested_record && nested_record->window_id == source_window_id && nested_record->parent_stack == root_stack_id);
        auto nested_children_before = model.children(source_window_id, nested_stack_id.value());
        Vector<WebView::SessionTabId> direct_ids;
        for (auto item : root_children_before) {
            if (item.kind != WebView::ModelItemId::Kind::Tab)
                continue;
            direct_ids.append(WebView::SessionTabId { item.value });
        }
        Vector<WebView::SessionTabId> nested_ids;
        for (auto item : nested_children_before) {
            VERIFY(item.kind == WebView::ModelItemId::Kind::Tab);
            nested_ids.append(WebView::SessionTabId { item.value });
        }
        VERIFY(direct_ids.size() + nested_ids.size() == expected_leaf_count);
        VERIFY(direct_ids.size() > 0 && nested_ids.size() > 0);
        for (auto id : direct_ids) {
            auto const* record = model.tab(id);
            VERIFY(record && record->window_id == source_window_id && record->parent_stack == root_stack_id);
            VERIFY(record->lifecycle == WebView::TabLifecycle::Dormant && !registry.host(id));
        }
        for (auto id : nested_ids) {
            auto const* record = model.tab(id);
            VERIFY(record && record->window_id == source_window_id && record->parent_stack == nested_stack_id);
            VERIFY(record->lifecycle == WebView::TabLifecycle::Dormant && !registry.host(id));
        }

        Vector<URL::URL> target_urls { URL::about_blank() };
        auto& target = application.new_window(target_urls, application.configuration_for_new_window(), BrowserWindow::IsPopupWindow::No, WebView::IsPrivate::No, nullptr, {}, ShowWindow::Yes);
        VERIFY(&target.session() == &source.session());
        auto target_window_id = target.m_logical_window_id;
        auto target_initial_id = target.current_tab()->logical_tab_id();
        auto* source_active_host = source.tab_host_for_id(dashboard_id);
        auto* target_active_host = target.tab_host_for_id(target_initial_id);
        auto* source_registry_host = registry.host(dashboard_id);
        auto* target_registry_host = registry.host(target_initial_id);
        VERIFY(source_active_host && source_active_host->is_loaded());
        VERIFY(target_active_host && target_active_host->is_loaded());
        VERIFY(source_registry_host && target_registry_host);
        auto* source_active_page = &source_active_host->view().page();
        auto* target_active_page = &target_active_host->view().page();
        auto source_active_before = model.active_tab(source_window_id);
        auto source_selected_before = model.selected_tab(source_window_id);
        auto target_active_before = model.active_tab(target_window_id);
        auto target_selected_before = model.selected_tab(target_window_id);
        auto target_roots_before = model.children(target_window_id);
        VERIFY(target_roots_before == Vector<WebView::ModelItemId> { WebView::ModelItemId::tab(target_initial_id) });
        auto hosts_before = registry.host_count();
        auto live_before = model.lifecycle_counts().live_tab_count;
        VERIFY(hosts_before == 2 && live_before == 2);

        auto database = MUST(Database::Database::create(Application::profile().paths().data, "Sessions"sv, { .foreign_keys = Database::Database::ForeignKeys::Yes }));
        auto source_snapshot_before = MUST(source.session().session_store->load_tab_model_snapshot(*source.m_session_window_id));
        auto target_snapshot_before = MUST(target.session().session_store->load_tab_model_snapshot(*target.m_session_window_id));
        auto failure_trigger = MUST(String::formatted("CREATE TRIGGER BrowserWindowScaleStackTransferFailure BEFORE UPDATE OF tab_model_snapshot ON Sessions WHEN NEW.id = {} BEGIN SELECT RAISE(ABORT, 'injected scale stack transfer failure'); END;", *target.m_session_window_id));
        MUST(database->execute_raw(failure_trigger.bytes_as_string_view()));

        auto& source_view = source.m_tabs_container->tab_strip().primary_strip();
        auto& target_view = target.m_tabs_container->tab_strip().primary_strip();
        auto target_rect = target_view.item_rect_global(WebView::ModelItemId::tab(target_initial_id));
        VERIFY(target_rect.has_value());
        auto ticket = TabStripViewTestAccess::issue(source_view, WebView::ModelItemId::stack(root_stack_id.value()));
        VERIFY(ticket.has_value());
        auto failed_drop = TabStripViewTestAccess::dispatch(target_view, &source_view, ticket->bytes_as_string_view(), target_rect->center(), WebView::ModelItemId::tab(target_initial_id));
        MUST(database->execute_raw("DROP TRIGGER BrowserWindowScaleStackTransferFailure;"sv));
        VERIFY(!failed_drop);
        VERIFY(model.children(source_window_id) == source_roots_before);
        VERIFY(model.children(source_window_id, root_stack_id.value()) == root_children_before);
        VERIFY(model.children(source_window_id, nested_stack_id.value()) == nested_children_before);
        VERIFY(model.children(target_window_id) == target_roots_before);
        VERIFY(registry.host_count() == hosts_before && model.lifecycle_counts().live_tab_count == live_before);
        VERIFY(registry.host(dashboard_id) == source_registry_host && registry.host(target_initial_id) == target_registry_host);
        VERIFY(&source_active_host->view().page() == source_active_page && &target_active_host->view().page() == target_active_page);
        VERIFY(model.active_tab(source_window_id) == source_active_before && model.selected_tab(source_window_id) == source_selected_before);
        VERIFY(model.active_tab(target_window_id) == target_active_before && model.selected_tab(target_window_id) == target_selected_before);
        VERIFY(MUST(source.session().session_store->load_tab_model_snapshot(*source.m_session_window_id)) == source_snapshot_before);
        VERIFY(MUST(target.session().session_store->load_tab_model_snapshot(*target.m_session_window_id)) == target_snapshot_before);

        ticket = TabStripViewTestAccess::issue(source_view, WebView::ModelItemId::stack(root_stack_id.value()));
        VERIFY(ticket.has_value());
        QEventLoop heartbeat_loop;
        bool heartbeat_fired = false;
        auto heartbeat_scheduled = std::chrono::steady_clock::now();
        QTimer::singleShot(1, &heartbeat_loop, [&] {
            heartbeat_fired = true;
            heartbeat_loop.quit();
        });
        auto transfer_started = std::chrono::steady_clock::now();
        auto accepted = TabStripViewTestAccess::dispatch(target_view, &source_view, ticket->bytes_as_string_view(), target_rect->center(), WebView::ModelItemId::tab(target_initial_id));
        auto transfer_finished = std::chrono::steady_clock::now();
        VERIFY(accepted);
        if (!heartbeat_fired)
            heartbeat_loop.exec();
        auto heartbeat_finished = std::chrono::steady_clock::now();
        auto transfer_microseconds = std::chrono::duration_cast<std::chrono::microseconds>(transfer_finished - transfer_started).count();
        auto heartbeat_delay_microseconds = std::chrono::duration_cast<std::chrono::microseconds>(heartbeat_finished - heartbeat_scheduled).count();
        outln("METRIC: root_stack_scale descendants={} transfer_us={} event_loop_heartbeat_delay_us={} (offscreen event-loop delay; not frame rate)", expected_leaf_count, transfer_microseconds, heartbeat_delay_microseconds);

        auto const* moved_root = model.stack(root_stack_id.value());
        auto const* moved_nested = model.stack(nested_stack_id.value());
        VERIFY(moved_root && moved_root->window_id == target_window_id && !moved_root->parent_stack.has_value());
        VERIFY(moved_nested && moved_nested->window_id == target_window_id && moved_nested->parent_stack == root_stack_id);
        VERIFY(model.children(source_window_id) == Vector<WebView::ModelItemId> { WebView::ModelItemId::tab(dashboard_id) });
        auto target_roots_after = model.children(target_window_id);
        VERIFY(target_roots_after == (Vector<WebView::ModelItemId> { WebView::ModelItemId::tab(target_initial_id), WebView::ModelItemId::stack(root_stack_id.value()) }));
        VERIFY(model.children(target_window_id, root_stack_id.value()) == root_children_before);
        VERIFY(model.children(target_window_id, nested_stack_id.value()) == nested_children_before);
        for (auto id : direct_ids) {
            auto const* record = model.tab(id);
            VERIFY(record && record->window_id == target_window_id && record->parent_stack == root_stack_id);
            VERIFY(record->lifecycle == WebView::TabLifecycle::Dormant && !registry.host(id));
        }
        for (auto id : nested_ids) {
            auto const* record = model.tab(id);
            VERIFY(record && record->window_id == target_window_id && record->parent_stack == nested_stack_id);
            VERIFY(record->lifecycle == WebView::TabLifecycle::Dormant && !registry.host(id));
        }
        VERIFY(registry.host_count() == hosts_before && model.lifecycle_counts().live_tab_count == live_before);
        VERIFY(registry.host(dashboard_id) == source_registry_host && registry.host(target_initial_id) == target_registry_host);
        VERIFY(&source_active_host->view().page() == source_active_page && &target_active_host->view().page() == target_active_page);
        VERIFY(model.active_tab(source_window_id) == source_active_before && model.selected_tab(source_window_id) == source_selected_before);
        VERIFY(model.active_tab(target_window_id) == target_active_before && model.selected_tab(target_window_id) == target_selected_before);

        auto saved_source = MUST(source.session().session_store->load_tab_model_snapshot(*source.m_session_window_id));
        auto saved_target = MUST(source.session().session_store->load_tab_model_snapshot(*target.m_session_window_id));
        VERIFY(saved_source.has_value() && saved_target.has_value());
        auto decoded_source = MUST(WebView::TabModelSnapshot::decode(saved_source->bytes_as_string_view()));
        auto decoded_target = MUST(WebView::TabModelSnapshot::decode(saved_target->bytes_as_string_view()));
        VERIFY(decoded_source.root_children == Vector<WebView::ModelItemId> { WebView::ModelItemId::tab(dashboard_id) });
        VERIFY(decoded_target.root_children == target_roots_after);
        auto persisted_root = decoded_target.stacks.find_if([&](auto const& stack) { return stack.stack.id == root_stack_id.value(); });
        auto persisted_nested = decoded_target.stacks.find_if([&](auto const& stack) { return stack.stack.id == nested_stack_id.value(); });
        VERIFY(persisted_root != decoded_target.stacks.end() && persisted_root->children == root_children_before);
        VERIFY(persisted_nested != decoded_target.stacks.end() && persisted_nested->children == nested_children_before);

        auto marker_path = root_stack_transfer_scale_marker_path();
        VERIFY(!marker_path.isEmpty());
        std::ofstream marker(marker_path.toStdString(), std::ios::out | std::ios::trunc);
        VERIFY(marker.is_open());
        marker << source_window_id << ' ' << target_window_id << ' ' << root_stack_id->value << ' ' << nested_stack_id->value << ' '
               << dashboard_id << ' ' << target_initial_id << ' ' << direct_ids.size() << ' ' << nested_ids.size() << '\n';
        for (auto id : direct_ids)
            marker << id << ' ';
        marker << '\n';
        for (auto id : nested_ids)
            marker << id << ' ';
        marker << '\n';
        marker.flush();
        VERIFY(marker.good());
    }

    static void verify_root_stack_transfer_scale_after_restart(BrowserWindow& frontmost_window)
    {
        auto marker_path = root_stack_transfer_scale_marker_path();
        VERIFY(!marker_path.isEmpty());
        std::ifstream marker(marker_path.toStdString());
        VERIFY(marker.is_open());
        i64 source_window_value = 0;
        i64 target_window_value = 0;
        i64 root_stack_value = 0;
        i64 nested_stack_value = 0;
        i64 dashboard_value = 0;
        i64 target_initial_value = 0;
        size_t direct_count = 0;
        size_t nested_count = 0;
        marker >> source_window_value >> target_window_value >> root_stack_value >> nested_stack_value
               >> dashboard_value >> target_initial_value >> direct_count >> nested_count;
        VERIFY(static_cast<bool>(marker));
        VERIFY(source_window_value > 0 && target_window_value > 0 && source_window_value != target_window_value);
        VERIFY(root_stack_value > 0 && nested_stack_value > 0 && dashboard_value > 0 && target_initial_value > 0);
        VERIFY(direct_count > 0 && nested_count > 0 && direct_count + nested_count == 3'000);
        Vector<WebView::SessionTabId> direct_ids;
        Vector<WebView::SessionTabId> nested_ids;
        for (size_t i = 0; i < direct_count; ++i) {
            i64 id = 0;
            marker >> id;
            VERIFY(id > 0);
            direct_ids.append(WebView::SessionTabId { id });
        }
        for (size_t i = 0; i < nested_count; ++i) {
            i64 id = 0;
            marker >> id;
            VERIFY(id > 0);
            nested_ids.append(WebView::SessionTabId { id });
        }
        VERIFY(static_cast<bool>(marker));

        auto& model = frontmost_window.session().tab_model();
        auto source_window_id = WebView::SessionWindowId { source_window_value };
        auto target_window_id = WebView::SessionWindowId { target_window_value };
        BrowserWindow* restored_source = nullptr;
        BrowserWindow* restored_target = nullptr;
        size_t restored_window_count = 0;
        for (auto* widget : QApplication::topLevelWidgets()) {
            auto* candidate = qobject_cast<BrowserWindow*>(widget);
            if (!candidate || &candidate->session() != &frontmost_window.session())
                continue;
            ++restored_window_count;
            if (candidate->m_logical_window_id == source_window_id)
                restored_source = candidate;
            if (candidate->m_logical_window_id == target_window_id)
                restored_target = candidate;
        }
        VERIFY(restored_window_count == 2 && restored_source && restored_target);

        auto root_stack_id = WebView::StackId { root_stack_value };
        auto nested_stack_id = WebView::StackId { nested_stack_value };
        auto dashboard_id = WebView::SessionTabId { dashboard_value };
        auto target_initial_id = WebView::SessionTabId { target_initial_value };
        Vector<WebView::ModelItemId> expected_root_children;
        for (auto id : direct_ids)
            expected_root_children.append(WebView::ModelItemId::tab(id));
        expected_root_children.append(WebView::ModelItemId::stack(nested_stack_id));
        Vector<WebView::ModelItemId> expected_nested_children;
        for (auto id : nested_ids)
            expected_nested_children.append(WebView::ModelItemId::tab(id));

        auto const* root_record = model.stack(root_stack_id);
        auto const* nested_record = model.stack(nested_stack_id);
        VERIFY(root_record && root_record->window_id == target_window_id && !root_record->parent_stack.has_value());
        VERIFY(nested_record && nested_record->window_id == target_window_id && nested_record->parent_stack == root_stack_id);
        VERIFY(model.children(source_window_id) == Vector<WebView::ModelItemId> { WebView::ModelItemId::tab(dashboard_id) });
        VERIFY(model.children(target_window_id) == (Vector<WebView::ModelItemId> { WebView::ModelItemId::tab(target_initial_id), WebView::ModelItemId::stack(root_stack_id) }));
        VERIFY(model.children(target_window_id, root_stack_id) == expected_root_children);
        VERIFY(model.children(target_window_id, nested_stack_id) == expected_nested_children);
        for (auto id : direct_ids) {
            auto const* record = model.tab(id);
            VERIFY(record && record->window_id == target_window_id && record->parent_stack == root_stack_id);
            VERIFY(record->lifecycle == WebView::TabLifecycle::Dormant);
            VERIFY(!restored_source->m_tabs_container->page_for_id(id) && !restored_target->m_tabs_container->page_for_id(id));
            VERIFY(!frontmost_window.session().tab_host_registry().host(id));
        }
        for (auto id : nested_ids) {
            auto const* record = model.tab(id);
            VERIFY(record && record->window_id == target_window_id && record->parent_stack == nested_stack_id);
            VERIFY(record->lifecycle == WebView::TabLifecycle::Dormant);
            VERIFY(!restored_source->m_tabs_container->page_for_id(id) && !restored_target->m_tabs_container->page_for_id(id));
            VERIFY(!frontmost_window.session().tab_host_registry().host(id));
        }
        VERIFY(model.active_tab(source_window_id) == Optional<WebView::SessionTabId> { dashboard_id });
        VERIFY(model.active_tab(target_window_id) == Optional<WebView::SessionTabId> { target_initial_id });
        VERIFY(model.selected_tab(source_window_id) == Optional<WebView::SessionTabId> { dashboard_id });
        VERIFY(model.selected_tab(target_window_id) == Optional<WebView::SessionTabId> { target_initial_id });
        VERIFY(restored_source->current_tab() && restored_source->current_tab()->logical_tab_id() == dashboard_id);
        VERIFY(restored_target->current_tab() && restored_target->current_tab()->logical_tab_id() == target_initial_id);
        VERIFY(restored_source->tab_host_for_id(dashboard_id) && restored_source->tab_host_for_id(dashboard_id)->is_loaded());
        VERIFY(restored_target->tab_host_for_id(target_initial_id) && restored_target->tab_host_for_id(target_initial_id)->is_loaded());
        VERIFY(frontmost_window.session().tab_host_registry().host_count() == 2);
        VERIFY(model.tab(dashboard_id)->url.scheme() == "about"sv);
        VERIFY(model.tab(target_initial_id)->url.scheme() == "about"sv);
    }

    static void verify_close_submenu(BrowserWindow& window)
    {
        auto current = window.m_tabs_container->current_tab_id();
        VERIFY(current.has_value());
        QTimer::singleShot(0, &window, [] {
            auto& menu = active_menu();
            auto* close_menu = menu.findChild<QMenu*>("TabCloseSubmenu");
            VERIFY(close_menu);
            VERIFY(action_named(*close_menu, "Close Tab"));
            VERIFY(action_named(*close_menu, "Close Tabs to the Left"));
            VERIFY(action_named(*close_menu, "Close Tabs to the Right"));
            VERIFY(action_named(*close_menu, "Close Other Tabs"));
            VERIFY(action_named(menu, "Reopen Closed Tab"));
            bool found_close_submenu = false;
            for (auto* action : menu.actions()) {
                if (!action->text().startsWith("Close"))
                    continue;
                VERIFY(action->menu() == close_menu);
                found_close_submenu = true;
            }
            VERIFY(found_close_submenu);
            menu.close();
        });
        window.show_model_item_context_menu(WebView::ModelItemId::tab(current.value()), window.mapToGlobal(QPoint { 80, 80 }));
    }

    static void verify_removed_target_is_safe(BrowserWindow& window, WebView::StackId parent_stack)
    {
        auto temporary_stack = window.create_nested_stack(parent_stack, "Temporary menu target"_string);
        VERIFY(!temporary_stack.is_error());
        auto id = temporary_stack.release_value();
        QTimer::singleShot(0, &window, [id, &window] {
            auto& menu = active_menu();
            auto* collapse_action = action_named(menu, "Collapse Stack");
            VERIFY(collapse_action);
            MUST(window.session().tab_model().ungroup_stack(id));
            click_action(menu, *collapse_action);
        });
        window.show_model_item_context_menu(WebView::ModelItemId::stack(id), window.mapToGlobal(QPoint { 80, 80 }));
        VERIFY(!window.session().tab_model().stack(id));
    }

    static void verify_stack_color_menu(BrowserWindow& window, WebView::StackId stack_id)
    {
        auto& model = window.session().tab_model();
        auto const* stack = model.stack(stack_id);
        VERIFY(stack && stack->window_id == window.m_logical_window_id);
        auto initial_name = stack->name;
        auto initial_collapsed = stack->collapsed;
        auto initial_children = model.children(window.m_logical_window_id, stack_id);
        auto initial_selected = window.m_tabs_container->current_tab_id();
        auto initial_active = model.active_tab(window.m_logical_window_id);
        auto initial_hosts = window.session().tab_host_registry().host_count();
        bool submenu_opened = false;
        bool color_action_triggered = false;
        bool parent_menu_hidden = false;
        bool menu_failsafe_fired = false;

        QTimer::singleShot(0, &window, [&] {
            auto& menu = active_menu();
            QObject::connect(&menu, &QMenu::aboutToHide, &menu, [&] { parent_menu_hidden = true; });
            auto* color_menu = menu.findChild<QMenu*>("StackColorSubmenu");
            VERIFY(color_menu);
            auto* color_action = action_named(menu, "Stack Color");
            VERIFY(color_action);
            auto action_rect = menu.actionGeometry(color_action);
            VERIFY(action_rect.isValid());
            QMouseEvent hover(QEvent::MouseMove, QPointF(action_rect.center()), QPointF(menu.mapToGlobal(action_rect.center())), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(&menu, &hover);
            QTimer::singleShot(250, &menu, [&menu, color_menu, &submenu_opened, &color_action_triggered] {
                if (!color_menu->isVisible()) {
                    menu.close();
                    return;
                }
                submenu_opened = true;
                auto* blue = action_named(*color_menu, "Blue");
                VERIFY(blue);
                QObject::connect(blue, &QAction::triggered, color_menu, [&color_action_triggered] { color_action_triggered = true; });
                click_action(*color_menu, *blue);
            });
            QTimer::singleShot(3000, &menu, [&menu, &menu_failsafe_fired] {
                if (menu.isVisible()) {
                    menu_failsafe_fired = true;
                    menu.close();
                }
            });
        });
        window.show_model_item_context_menu(WebView::ModelItemId::stack(stack_id), window.mapToGlobal(QPoint { 80, 80 }));
        VERIFY(submenu_opened);
        VERIFY(color_action_triggered);
        VERIFY(parent_menu_hidden);
        VERIFY(!menu_failsafe_fired);

        auto const* updated = model.stack(stack_id);
        VERIFY(updated && updated->window_id == window.m_logical_window_id);
        VERIFY(updated->color == "#4dabf7"sv);
        VERIFY(updated->name == initial_name);
        VERIFY(updated->collapsed == initial_collapsed);
        VERIFY(model.children(window.m_logical_window_id, stack_id) == initial_children);
        VERIFY(model.active_tab(window.m_logical_window_id) == initial_active);
        VERIFY(window.m_tabs_container->current_tab_id() == initial_selected);
        VERIFY(window.session().tab_host_registry().host_count() == initial_hosts);

        window.flush_tab_model_snapshot();
        auto saved = stored_snapshot(window);
        VERIFY(saved.has_value());
        auto persisted = saved->stacks.find_if([&](auto const& row) { return row.stack.id == stack_id; });
        VERIFY(persisted != saved->stacks.end());
        VERIFY(persisted->stack.color == "#4dabf7"sv);

        auto stale_stack_result = window.create_nested_stack(stack_id, "Temporary color menu target"_string);
        VERIFY(!stale_stack_result.is_error());
        auto stale_stack_id = stale_stack_result.release_value();
        auto hosts_before_stale_menu = window.session().tab_host_registry().host_count();
        bool stale_submenu_opened = false;
        bool stale_color_action_triggered = false;
        bool stale_parent_menu_hidden = false;
        bool stale_menu_failsafe_fired = false;
        QTimer::singleShot(0, &window, [stale_stack_id, &window, &stale_submenu_opened, &stale_color_action_triggered, &stale_parent_menu_hidden, &stale_menu_failsafe_fired] {
            auto& menu = active_menu();
            QObject::connect(&menu, &QMenu::aboutToHide, &menu, [&stale_parent_menu_hidden] { stale_parent_menu_hidden = true; });
            auto* color_menu = menu.findChild<QMenu*>("StackColorSubmenu");
            VERIFY(color_menu);
            auto* color_action = action_named(menu, "Stack Color");
            VERIFY(color_action);
            auto action_rect = menu.actionGeometry(color_action);
            VERIFY(action_rect.isValid());
            QMouseEvent hover(QEvent::MouseMove, QPointF(action_rect.center()), QPointF(menu.mapToGlobal(action_rect.center())), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(&menu, &hover);
            QTimer::singleShot(250, &menu, [&menu, color_menu, stale_stack_id, &window, &stale_submenu_opened, &stale_color_action_triggered] {
                if (!color_menu->isVisible()) {
                    menu.close();
                    return;
                }
                stale_submenu_opened = true;
                auto* blue = action_named(*color_menu, "Blue");
                VERIFY(blue);
                QObject::connect(blue, &QAction::triggered, color_menu, [&stale_color_action_triggered] { stale_color_action_triggered = true; });
                MUST(window.session().tab_model().ungroup_stack(stale_stack_id));
                click_action(*color_menu, *blue);
            });
            QTimer::singleShot(3000, &menu, [&menu, &stale_menu_failsafe_fired] {
                if (menu.isVisible()) {
                    stale_menu_failsafe_fired = true;
                    menu.close();
                }
            });
        });
        window.show_model_item_context_menu(WebView::ModelItemId::stack(stale_stack_id), window.mapToGlobal(QPoint { 80, 80 }));
        VERIFY(stale_submenu_opened);
        VERIFY(stale_color_action_triggered);
        VERIFY(stale_parent_menu_hidden);
        VERIFY(!stale_menu_failsafe_fired);
        VERIFY(!model.stack(stale_stack_id));
        VERIFY(window.session().tab_host_registry().host_count() == hosts_before_stale_menu);
    }

    static void verify_search_existing_stack(BrowserWindow& window)
    {
        auto& model = window.session().tab_model();
        auto& registry = window.session().tab_host_registry();

        Optional<WebView::SessionTabId> source_id;
        Vector<WebView::ModelItemId> pending;
        auto root_children = model.children(window.m_logical_window_id);
        for (auto it = root_children.rbegin(); it != root_children.rend(); ++it)
            pending.append(*it);
        auto active_before_setup = model.active_tab(window.m_logical_window_id);
        auto selected_before_setup = model.selected_tab(window.m_logical_window_id);
        while (!pending.is_empty() && !source_id.has_value()) {
            auto item = pending.take_last();
            if (item.kind == WebView::ModelItemId::Kind::Stack) {
                auto const* stack = model.stack({ item.value });
                if (!stack || stack->window_id != window.m_logical_window_id || stack->collapsed)
                    continue;
                auto children = model.children(window.m_logical_window_id, stack->id);
                for (auto it = children.rbegin(); it != children.rend(); ++it)
                    pending.append(*it);
                continue;
            }
            if (item.kind != WebView::ModelItemId::Kind::Tab)
                continue;
            auto const* record = model.tab(item.value);
            if (record && record->window_id == window.m_logical_window_id && !record->pinned
                && record->lifecycle == WebView::TabLifecycle::Dormant
                && active_before_setup != record->id && selected_before_setup != record->id)
                source_id = record->id;
        }
        VERIFY(source_id.has_value());
        auto const* original_source = model.tab(source_id.value());
        VERIFY(original_source);
        auto original_parent = original_source->parent_stack;
        auto original_siblings = model.children(window.m_logical_window_id, original_parent);
        auto original_index = original_siblings.find_first_index(WebView::ModelItemId::tab(source_id.value()));
        VERIFY(original_index.has_value());

        Vector<WebView::StackId> temporary_stacks;
        temporary_stacks.ensure_capacity(106);
        Optional<WebView::StackId> searched_target;
        Optional<WebView::StackId> stale_target;
        for (size_t index = 0; index < 106; ++index) {
            auto id = window.unused_stack_id();
            VERIFY(id.has_value());
            String name;
            if (index == 104)
                name = "Search fixture target beyond first 100"_string;
            else if (index == 105)
                name = "Search fixture stale target"_string;
            else
                name = MUST(String::formatted("Search fixture filler {}", index));
            auto created = model.create_stack({ .id = id.value(), .window_id = window.m_logical_window_id, .name = AK::move(name) });
            VERIFY(!created.is_error());
            temporary_stacks.append(id.value());
            if (index == 104)
                searched_target = id.value();
            if (index == 105)
                stale_target = id.value();
        }
        VERIFY(searched_target.has_value() && stale_target.has_value());

        size_t next_search_case_id = 0;
        auto search_and_choose = [&](QString const& query, Optional<WebView::StackId> target, bool cancel_input, bool inspect_limit, bool remove_target_before_choose) {
            QObject operation_scope(&window);
            auto native_case_id = next_search_case_id++;
            auto native_x11 = qEnvironmentVariable("LADYBIRD_TAB_STACK_SEARCH_NATIVE_X11") == QStringLiteral("1");
            bool submenu_opened = false;
            bool search_action_triggered = false;
            bool dialog_handled = false;
            bool dialog_submit_attempted = false;
            bool results_menu_seen = false;
            bool refine_notice_seen = false;
            bool result_action_triggered = false;
            bool result_action_observer_connected = false;
            bool chosen_action_found = false;
            bool native_root_request_sent = false;
            bool native_submenu_request_sent = false;
            bool native_dialog_request_sent = false;
            bool result_native_request_sent = false;
            bool stale_target_removed = false;
            bool escape_key_posted = false;
            bool failsafe_fired = false;
            int last_search_phase = 0;
            size_t scheduled_driver_calls = 0;
            size_t entered_driver_calls = 0;
            size_t phase2_driver_calls = 0;
            auto deadline = Clock::now() + std::chrono::seconds(5);
            auto phase_driver = std::make_shared<std::function<void()>>();
            std::weak_ptr<std::function<void()>> weak_phase_driver = phase_driver;
            auto schedule_phase_driver = [weak_phase_driver, &operation_scope, &scheduled_driver_calls, &entered_driver_calls](int delay_ms) {
                ++scheduled_driver_calls;
                QTimer::singleShot(delay_ms, &operation_scope, [weak_phase_driver, &entered_driver_calls] {
                    if (auto driver = weak_phase_driver.lock()) {
                        ++entered_driver_calls;
                        (*driver)();
                    }
                });
            };

            QTimer failsafe;
            failsafe.setSingleShot(true);
            QObject::connect(&failsafe, &QTimer::timeout, &window, [&] {
                failsafe_fired = true;
                auto* modal = QApplication::activeModalWidget();
                auto* popup = QApplication::activePopupWidget();
                auto* dialog = qobject_cast<QInputDialog*>(modal);
                auto* editor = dialog ? dialog->findChild<QLineEdit*>() : nullptr;
                auto* results_popup = qobject_cast<QMenu*>(popup);
                auto* active_action = results_popup ? results_popup->activeAction() : nullptr;
                auto active_action_id = active_action && active_action->data().isValid() ? active_action->data().toLongLong() : -1;
                auto* focus_widget = QApplication::focusWidget();
                std::fprintf(stderr,
                    "[stack-search-harness] timed out case=%zu phase=%d inspect=%d cancel=%d stale=%d target=%d submenu=%d action=%d dialog=%d submit=%d input_matches=%d results_seen=%d chosen=%d native_root=%d native_submenu=%d native_dialog=%d native_result=%d escape_key=%d scheduled=%zu entered=%zu phase2=%zu popup_visible=%d active_action_data=%d active_action_enabled=%d active_action_id=%lld focus=%s modal=%s popup=%s\n",
                    native_case_id,
                    last_search_phase, inspect_limit, cancel_input, remove_target_before_choose, target.has_value(),
                    submenu_opened, search_action_triggered, dialog_handled, dialog_submit_attempted,
                    editor && editor->text() == query, results_menu_seen, chosen_action_found, native_root_request_sent, native_submenu_request_sent, native_dialog_request_sent, result_native_request_sent, escape_key_posted,
                    scheduled_driver_calls, entered_driver_calls, phase2_driver_calls,
                    results_popup && results_popup->isVisible(), active_action && active_action->data().isValid(), active_action && active_action->isEnabled(), active_action_id,
                    focus_widget ? focus_widget->metaObject()->className() : "(none)",
                    modal ? modal->metaObject()->className() : "(none)",
                    popup ? popup->objectName().toUtf8().constData() : "(none)");
                std::fflush(stderr);
                if (modal)
                    modal->close();
                if (popup)
                    popup->close();
            });
            failsafe.start(5000);

            QTimer::singleShot(0, &operation_scope, [&, phase_driver, schedule_phase_driver] {
                auto& context_menu = active_menu();
                QPointer<QMenu> context_guard(&context_menu);
                auto* add_to_stack = context_menu.findChild<QMenu*>("AddToExistingStackSubmenu");
                auto* parent_action = action_named(context_menu, "Add to Existing Stack");
                VERIFY(add_to_stack && parent_action);
                QPointer<QMenu> submenu_guard(add_to_stack);
                auto* search_action = add_to_stack->findChild<QAction*>("SearchExistingStacksAction");
                VERIFY(search_action);
                if (target.has_value()) {
                    bool listed_in_initial_menu = false;
                    for (auto* action : add_to_stack->actions()) {
                        if (action->data().isValid() && action->data().toLongLong() == target->value)
                            listed_in_initial_menu = true;
                    }
                    VERIFY(!listed_in_initial_menu);
                }
                auto parent_action_rect = context_menu.actionGeometry(parent_action);
                VERIFY(parent_action_rect.isValid() && parent_action_rect.intersects(context_menu.rect()));
                VERIFY(parent_action->isEnabled());
                if (native_x11) {
                    Vector<QAction*> eligible_actions;
                    for (auto* action : context_menu.actions()) {
                        if (action->isVisible() && action->isEnabled() && !action->isSeparator())
                            eligible_actions.append(action);
                    }
                    auto target_iterator = find(eligible_actions.begin(), eligible_actions.end(), parent_action);
                    VERIFY(target_iterator != eligible_actions.end());
                    auto target_index = static_cast<size_t>(target_iterator - eligible_actions.begin());
                    auto* initial_action = context_menu.activeAction();
                    Optional<size_t> initial_index;
                    if (initial_action) {
                        auto initial_iterator = find(eligible_actions.begin(), eligible_actions.end(), initial_action);
                        if (initial_iterator != eligible_actions.end())
                            initial_index = static_cast<size_t>(initial_iterator - eligible_actions.begin());
                    }
                    auto down_count = initial_index.has_value()
                        ? (target_index + eligible_actions.size() - initial_index.value()) % eligible_actions.size()
                        : target_index + 1;
                    native_root_request_sent = true;
                    auto encoded_initial_index = initial_action ? (initial_index.has_value() ? static_cast<long long>(initial_index.value()) : -2LL) : -1LL;
                    std::fprintf(stdout, "STACK_SEARCH_NATIVE_ROOT %zu %llu %zu %lld %zu %zu\n", native_case_id, static_cast<unsigned long long>(context_menu.winId()), eligible_actions.size(), encoded_initial_index, target_index, down_count);
                    std::fflush(stdout);
                } else {
                    context_menu.setActiveAction(parent_action);
                    QKeyEvent open_submenu(QEvent::KeyPress, Qt::Key_Right, Qt::NoModifier);
                    QApplication::sendEvent(&context_menu, &open_submenu);
                }

                // A repeating QTimer cannot recursively run while its callback enters a
                // nested modal/menu loop. Each continuation is a fresh single-shot event.
                // Later phases inspect the active modal/popup rather than old menu objects.
                *phase_driver = [&, context_guard, submenu_guard, search_action, schedule_phase_driver, phase = 0]() mutable {
                    if (Clock::now() >= deadline)
                        return;
                    if (phase == 2)
                        ++phase2_driver_calls;
                    if (phase == 0) {
                        if (!context_guard || !submenu_guard)
                            return;
                        if (!submenu_guard->isVisible()) {
                            schedule_phase_driver(10);
                            return;
                        }
                        submenu_opened = true;
                        QObject::connect(search_action, &QAction::triggered, submenu_guard, [&] { search_action_triggered = true; });
                        phase = 1;
                        last_search_phase = phase;
                        if (native_x11) {
                            if (!native_submenu_request_sent) {
                                native_submenu_request_sent = true;
                                auto search_is_active = submenu_guard->activeAction() == search_action;
                                std::fprintf(stdout, "STACK_SEARCH_NATIVE_SUBMENU %zu %llu %d\n", native_case_id, static_cast<unsigned long long>(submenu_guard->winId()), search_is_active);
                                std::fflush(stdout);
                            }
                        } else {
                            // Search is the first submenu action; preserve the accepted
                            // offscreen synthetic keyboard route for this navigation step.
                            QKeyEvent home(QEvent::KeyPress, Qt::Key_Home, Qt::NoModifier);
                            QApplication::sendEvent(submenu_guard.data(), &home);
                            schedule_phase_driver(10);
                            QCoreApplication::postEvent(submenu_guard.data(), new QKeyEvent(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier));
                        }
                        schedule_phase_driver(10);
                        return;
                    }
                    if (phase == 1) {
                        auto* dialog = qobject_cast<QInputDialog*>(QApplication::activeModalWidget());
                        if (!dialog) {
                            schedule_phase_driver(10);
                            return;
                        }
                        dialog_handled = true;
                        if (native_x11) {
                            if (!native_dialog_request_sent) {
                                auto* query_editor = dialog->findChild<QLineEdit*>();
                                VERIFY(query_editor);
                                auto input_global = query_editor->mapToGlobal(query_editor->rect().center());
                                native_dialog_request_sent = true;
                                dialog_submit_attempted = !cancel_input;
                                phase = 2;
                                last_search_phase = phase;
                                std::fprintf(stdout, "STACK_SEARCH_NATIVE_DIALOG %zu %llu %d %d\n", native_case_id, static_cast<unsigned long long>(dialog->winId()), input_global.x(), input_global.y());
                                std::fflush(stdout);
                            }
                            schedule_phase_driver(10);
                            return;
                        }
                        if (cancel_input) {
                            dialog->reject();
                            return;
                        }
                        dialog->setTextValue(query);
                        auto* query_editor = dialog->findChild<QLineEdit*>();
                        if (!query_editor)
                            return;
                        query_editor->setFocus();
                        phase = 2;
                        last_search_phase = phase;
                        dialog_submit_attempted = true;
                        schedule_phase_driver(10);
                        QCoreApplication::postEvent(query_editor, new QKeyEvent(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier));
                        return;
                    }
                    auto* results_menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
                    if (!results_menu || results_menu->objectName() != "MatchingStacksMenu") {
                        schedule_phase_driver(10);
                        return;
                    }
                    results_menu_seen = true;
                    QPointer<QMenu> results_guard(results_menu);
                    size_t data_action_count = 0;
                    QAction* chosen_action = nullptr;
                    for (auto* action : results_menu->actions()) {
                        if (!action->data().isValid()) {
                            if (action->text().contains("refine your search", Qt::CaseInsensitive))
                                refine_notice_seen = true;
                            continue;
                        }
                        if (target.has_value() && action->data().toLongLong() == target->value) {
                            chosen_action = action;
                        }
                        ++data_action_count;
                    }
                    if (inspect_limit) {
                        VERIFY(data_action_count == 100);
                        VERIFY(refine_notice_seen);
                        if (native_x11) {
                            if (!result_native_request_sent) {
                                result_native_request_sent = true;
                                escape_key_posted = true;
                                std::fprintf(stdout, "STACK_SEARCH_NATIVE_RESULTS %zu %llu\n", native_case_id, static_cast<unsigned long long>(results_guard->winId()));
                                std::fflush(stdout);
                            }
                            schedule_phase_driver(10);
                            return;
                        }
                        escape_key_posted = true;
                        QCoreApplication::postEvent(results_guard.data(), new QKeyEvent(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier));
                        return;
                    }
                    if (!chosen_action) {
                        schedule_phase_driver(10);
                        return;
                    }
                    chosen_action_found = true;
                    if (remove_target_before_choose && !stale_target_removed) {
                        VERIFY(target.has_value());
                        auto removed = model.ungroup_stack(target.value());
                        VERIFY(!removed.is_error());
                        stale_target_removed = true;
                    }
                    if (!result_action_observer_connected) {
                        QObject::connect(chosen_action, &QAction::triggered, results_menu, [&] { result_action_triggered = true; });
                        result_action_observer_connected = true;
                    }
                    if (native_x11) {
                        if (!result_native_request_sent) {
                            result_native_request_sent = true;
                            Vector<QAction*> eligible_actions;
                            for (auto* action : results_guard->actions()) {
                                if (action->isVisible() && action->isEnabled() && !action->isSeparator())
                                    eligible_actions.append(action);
                            }
                            auto target_iterator = find(eligible_actions.begin(), eligible_actions.end(), chosen_action);
                            VERIFY(target_iterator != eligible_actions.end());
                            auto target_index = static_cast<size_t>(target_iterator - eligible_actions.begin());
                            auto* initial_action = results_guard->activeAction();
                            Optional<size_t> initial_index;
                            if (initial_action) {
                                auto initial_iterator = find(eligible_actions.begin(), eligible_actions.end(), initial_action);
                                if (initial_iterator != eligible_actions.end())
                                    initial_index = static_cast<size_t>(initial_iterator - eligible_actions.begin());
                            }
                            auto down_count = initial_index.has_value()
                                ? (target_index + eligible_actions.size() - initial_index.value()) % eligible_actions.size()
                                : target_index + 1;
                            auto encoded_initial_index = initial_action ? (initial_index.has_value() ? static_cast<long long>(initial_index.value()) : -2LL) : -1LL;
                            std::fprintf(stdout, "STACK_SEARCH_NATIVE_RESULTS %zu %llu %zu %lld %zu %zu %lld\n", native_case_id, static_cast<unsigned long long>(results_guard->winId()), eligible_actions.size(), encoded_initial_index, target_index, down_count, static_cast<long long>(target->value));
                            std::fflush(stdout);
                        }
                        schedule_phase_driver(10);
                        return;
                    }

                    // Offscreen keeps its previously accepted pointer result path. It does
                    // not emulate a focused native popup keyboard route.
                    click_action(*results_guard.data(), *chosen_action);
                };
                schedule_phase_driver(10);
            });
            window.show_model_item_context_menu(WebView::ModelItemId::tab(source_id.value()), window.mapToGlobal(QPoint { 80, 80 }));
            failsafe.stop();
            VERIFY(submenu_opened);
            VERIFY(search_action_triggered);
            VERIFY(dialog_handled);
            VERIFY(!failsafe_fired);
            if (cancel_input) {
                VERIFY(!results_menu_seen);
                VERIFY(!result_action_triggered);
            } else {
                VERIFY(results_menu_seen);
                if (!inspect_limit)
                    VERIFY(result_action_triggered);
            }
        };

        auto source_record = model.tab(source_id.value());
        VERIFY(source_record && source_record->lifecycle == WebView::TabLifecycle::Dormant);
        auto active_before = model.active_tab(window.m_logical_window_id);
        auto selected_before = model.selected_tab(window.m_logical_window_id);
        auto host_count_before = registry.host_count();
        auto live_count_before = model.lifecycle_counts().live_tab_count;
        auto same_record_state = [](WebView::TabModelRecord const& left, WebView::TabModelRecord const& right) {
            return left.id == right.id
                && left.window_id == right.window_id
                && left.parent_stack == right.parent_stack
                && left.title == right.title
                && left.url.serialize() == right.url.serialize()
                && left.pinned == right.pinned
                && left.keep_awake == right.keep_awake
                && left.lifecycle == right.lifecycle
                && left.generation == right.generation
                && left.last_active == right.last_active;
        };
        auto same_record_except_title = [&](WebView::TabModelRecord const& left, WebView::TabModelRecord const& right) {
            auto left_without_title = left;
            auto right_without_title = right;
            left_without_title.title = {};
            right_without_title.title = {};
            return same_record_state(left_without_title, right_without_title);
        };
        auto same_stack_state = [](WebView::TabModelStack const& left, WebView::TabModelStack const& right) {
            return left.id == right.id
                && left.window_id == right.window_id
                && left.parent_stack == right.parent_stack
                && left.name == right.name
                && left.color == right.color
                && left.collapsed == right.collapsed
                && left.keep_awake == right.keep_awake
                && left.last_active_tab == right.last_active_tab
                && left.descendant_count == right.descendant_count;
        };
        auto run_cancellation_case = [&](char const* label, QString const& query, bool cancel_input, bool inspect_limit) {
            auto revision_before = model.revision();
            auto source_before = *model.tab(source_id.value());
            Optional<WebView::TabModelRecord> source_record_before = source_before;
            auto active_before_case = model.active_tab(window.m_logical_window_id);
            auto selected_before_case = model.selected_tab(window.m_logical_window_id);
            auto root_children_before = model.children(window.m_logical_window_id);
            auto hosts_before = registry.host_count();
            auto counts_before = model.lifecycle_counts();
            Optional<WebView::TabModelRecord> active_record_before;
            if (active_before_case.has_value() && model.tab(active_before_case.value()))
                active_record_before = *model.tab(active_before_case.value());

            Vector<WebView::TabModelStack> stacks_before;
            Vector<Vector<WebView::ModelItemId>> stack_children_before;
            for (auto stack_id : temporary_stacks) {
                if (auto const* stack = model.stack(stack_id)) {
                    stacks_before.append(*stack);
                    stack_children_before.append(model.children(window.m_logical_window_id, stack_id));
                }
            }

            Vector<WebView::TabModelDelta> deltas;
            Vector<WebView::TabModelRecord> active_records_after_delta;
            auto observer_result = model.add_change_observer([&](auto const& delta) {
                deltas.append(delta);
                if (active_before_case.has_value()) {
                    if (auto const* active_record = model.tab(active_before_case.value()))
                        active_records_after_delta.append(*active_record);
                }
            });
            VERIFY(!observer_result.is_error());
            auto observer_id = observer_result.release_value();
            {
                ScopeGuard remove_observer = [&] { model.remove_change_observer(observer_id); };
                search_and_choose(query, {}, cancel_input, inspect_limit, false);
            }

            auto const* source_after_pointer = model.tab(source_id.value());
            VERIFY(source_after_pointer);
            auto source_after = *source_after_pointer;
            Optional<WebView::TabModelRecord> source_record_after = source_after;
            auto active_after_case = model.active_tab(window.m_logical_window_id);
            auto selected_after_case = model.selected_tab(window.m_logical_window_id);
            auto root_children_after = model.children(window.m_logical_window_id);
            auto hosts_after = registry.host_count();
            auto counts_after = model.lifecycle_counts();
            Optional<WebView::TabModelRecord> active_record_after;
            if (active_after_case.has_value() && model.tab(active_after_case.value()))
                active_record_after = *model.tab(active_after_case.value());

            Vector<WebView::TabModelStack> stacks_after;
            Vector<Vector<WebView::ModelItemId>> stack_children_after;
            for (auto stack_id : temporary_stacks) {
                if (auto const* stack = model.stack(stack_id)) {
                    stacks_after.append(*stack);
                    stack_children_after.append(model.children(window.m_logical_window_id, stack_id));
                }
            }

            bool source_unchanged = same_record_state(source_before, source_after);
            bool topology_unchanged = root_children_before == root_children_after
                && stack_children_before == stack_children_after
                && stacks_before.size() == stacks_after.size();
            for (size_t index = 0; topology_unchanged && index < stacks_before.size(); ++index)
                topology_unchanged = same_stack_state(stacks_before[index], stacks_after[index]);
            bool active_and_selected_unchanged = active_before_case == active_after_case && selected_before_case == selected_after_case;
            bool hosts_unchanged = hosts_before == hosts_after;
            bool counts_unchanged = counts_before.logical_tab_count == counts_after.logical_tab_count
                && counts_before.dormant_tab_count == counts_after.dormant_tab_count
                && counts_before.loading_tab_count == counts_after.loading_tab_count
                && counts_before.live_tab_count == counts_after.live_tab_count
                && counts_before.hibernating_tab_count == counts_after.hibernating_tab_count
                && counts_before.hibernated_tab_count == counts_after.hibernated_tab_count
                && counts_before.failed_tab_count == counts_after.failed_tab_count
                && counts_before.stack_count == counts_after.stack_count;
            bool revision_unchanged = revision_before == model.revision();
            bool only_active_title_updates = active_before_case.has_value()
                && active_record_before.has_value()
                && deltas.size() == active_records_after_delta.size()
                && model.revision() >= revision_before
                && model.revision() - revision_before == deltas.size();
            auto previous_active_record = active_record_before;
            for (size_t index = 0; only_active_title_updates && index < deltas.size(); ++index) {
                auto const& delta = deltas[index];
                auto const active_item = WebView::ModelItemId::tab(active_before_case.value());
                auto const& record_after_delta = active_records_after_delta[index];
                only_active_title_updates = delta.revision == revision_before + index + 1
                    && delta.inserted.is_empty()
                    && delta.removed.is_empty()
                    && delta.moved.is_empty()
                    && delta.updated.size() == 1
                    && delta.updated[0] == active_item
                    && previous_active_record.has_value()
                    && previous_active_record->title != record_after_delta.title
                    && same_record_except_title(previous_active_record.value(), record_after_delta);
                previous_active_record = record_after_delta;
            }
            if (only_active_title_updates && !deltas.is_empty()) {
                only_active_title_updates = active_record_after.has_value()
                    && previous_active_record.has_value()
                    && same_record_state(previous_active_record.value(), active_record_after.value());
            }
            bool revision_accounted = (revision_unchanged && deltas.is_empty()) || only_active_title_updates;

            if (!source_unchanged || !topology_unchanged || !active_and_selected_unchanged || !hosts_unchanged || !counts_unchanged || !revision_accounted) {
                auto print_record = [](char const* tag, Optional<WebView::TabModelRecord> const& record) {
                    if (!record.has_value()) {
                        std::fprintf(stderr, "[stack-search-cancel-diagnostic] %s=<absent>\n", tag);
                        return;
                    }
                    auto title = record->title.bytes();
                    auto url = record->url.serialize();
                    auto url_bytes = url.bytes();
                    std::fprintf(stderr, "[stack-search-cancel-diagnostic] %s id=%lld window=%lld parent=%lld title=%.*s url=%.*s pinned=%d keep_awake=%d lifecycle=%u generation=%llu\n",
                        tag, static_cast<long long>(record->id), static_cast<long long>(record->window_id),
                        record->parent_stack.has_value() ? static_cast<long long>(record->parent_stack->value) : -1,
                        static_cast<int>(title.size()), title.data(), static_cast<int>(url_bytes.size()), url_bytes.data(),
                        record->pinned, record->keep_awake, static_cast<unsigned>(record->lifecycle), static_cast<unsigned long long>(record->generation));
                };
                auto print_items = [](char const* tag, Vector<WebView::ModelItemId> const& items) {
                    std::fprintf(stderr, "[stack-search-cancel-diagnostic] %s=", tag);
                    for (size_t index = 0; index < items.size(); ++index) {
                        auto const& item = items[index];
                        std::fprintf(stderr, "%s%u:%lld", index == 0 ? "" : ",", static_cast<unsigned>(item.kind), static_cast<long long>(item.value));
                    }
                    std::fputc('\n', stderr);
                };
                auto print_stack = [](char const* tag, WebView::TabModelStack const& stack) {
                    auto name = stack.name.bytes();
                    auto color = stack.color.bytes();
                    std::fprintf(stderr, "[stack-search-cancel-diagnostic] %s id=%lld window=%lld parent=%lld name=%.*s color=%.*s collapsed=%d keep_awake=%d last_active=%lld descendants=%zu\n",
                        tag, static_cast<long long>(stack.id.value), static_cast<long long>(stack.window_id),
                        stack.parent_stack.has_value() ? static_cast<long long>(stack.parent_stack->value) : -1,
                        static_cast<int>(name.size()), name.data(), static_cast<int>(color.size()), color.data(), stack.collapsed,
                        stack.keep_awake, stack.last_active_tab.has_value() ? static_cast<long long>(stack.last_active_tab.value()) : -1,
                        stack.descendant_count);
                };
                auto optional_tab_id = [](Optional<WebView::SessionTabId> id) { return id.has_value() ? static_cast<long long>(id.value()) : -1LL; };
                std::fprintf(stderr, "[stack-search-cancel-diagnostic] case=%s revision=%llu->%llu source_unchanged=%d topology_unchanged=%d active_selected_unchanged=%d active=%lld->%lld selected=%lld->%lld hosts=%zu->%zu logical=%zu->%zu live=%zu->%zu dormant=%zu->%zu loading=%zu->%zu hibernating=%zu->%zu hibernated=%zu->%zu failed=%zu->%zu stacks=%zu->%zu\n",
                    label, static_cast<unsigned long long>(revision_before), static_cast<unsigned long long>(model.revision()),
                    source_unchanged, topology_unchanged, active_and_selected_unchanged,
                    optional_tab_id(active_before_case), optional_tab_id(active_after_case), optional_tab_id(selected_before_case), optional_tab_id(selected_after_case),
                    hosts_before, hosts_after, counts_before.logical_tab_count, counts_after.logical_tab_count,
                    counts_before.live_tab_count, counts_after.live_tab_count, counts_before.dormant_tab_count, counts_after.dormant_tab_count,
                    counts_before.loading_tab_count, counts_after.loading_tab_count, counts_before.hibernating_tab_count, counts_after.hibernating_tab_count,
                    counts_before.hibernated_tab_count, counts_after.hibernated_tab_count, counts_before.failed_tab_count, counts_after.failed_tab_count,
                    counts_before.stack_count, counts_after.stack_count);
                print_record("source_before", source_record_before);
                print_record("source_after", source_record_after);
                print_record("active_before", active_record_before);
                print_record("active_after", active_record_after);
                print_items("root_before", root_children_before);
                print_items("root_after", root_children_after);
                for (size_t index = 0; index < min(stack_children_before.size(), stack_children_after.size()); ++index) {
                    std::fprintf(stderr, "[stack-search-cancel-diagnostic] stack_metadata_unchanged=%d children=%zu->%zu\n",
                        same_stack_state(stacks_before[index], stacks_after[index]), stack_children_before[index].size(), stack_children_after[index].size());
                    print_stack("stack_before", stacks_before[index]);
                    print_stack("stack_after", stacks_after[index]);
                    print_items("stack_children_before", stack_children_before[index]);
                    print_items("stack_children_after", stack_children_after[index]);
                }
                for (auto const& delta : deltas) {
                    std::fprintf(stderr, "[stack-search-cancel-diagnostic] delta revision=%llu sizes inserted=%zu removed=%zu moved=%zu updated=%zu\n",
                        static_cast<unsigned long long>(delta.revision), delta.inserted.size(), delta.removed.size(), delta.moved.size(), delta.updated.size());
                    print_items("delta_inserted", delta.inserted);
                    print_items("delta_removed", delta.removed);
                    print_items("delta_moved", delta.moved);
                    print_items("delta_updated", delta.updated);
                }
                std::fflush(stderr);
            }

            VERIFY(counts_unchanged);
            if (!revision_unchanged) {
                std::fprintf(stderr, "[stack-search-cancel-diagnostic] accepted title-only active metadata case=%s revisions=%llu->%llu title_deltas=%zu\n",
                    label, static_cast<unsigned long long>(revision_before), static_cast<unsigned long long>(model.revision()), deltas.size());
                std::fflush(stderr);
            }
            VERIFY(revision_accounted);
            VERIFY(source_unchanged);
            VERIFY(topology_unchanged);
            VERIFY(active_and_selected_unchanged);
            VERIFY(hosts_unchanged);
            VERIFY(source_after.lifecycle == WebView::TabLifecycle::Dormant);
        };

        run_cancellation_case("cap", QStringLiteral("Search fixture"), false, true);
        run_cancellation_case("dialog-escape", QStringLiteral("Search fixture target beyond first 100"), true, false);
        search_and_choose(QStringLiteral("Search fixture target beyond first 100"), searched_target, false, false, false);
        auto const* moved_source = model.tab(source_id.value());
        VERIFY(moved_source && moved_source->parent_stack == searched_target);
        VERIFY(model.children(window.m_logical_window_id, searched_target).contains_slow(WebView::ModelItemId::tab(source_id.value())));
        VERIFY(moved_source->lifecycle == WebView::TabLifecycle::Dormant);
        VERIFY(model.active_tab(window.m_logical_window_id) == active_before);
        VERIFY(model.selected_tab(window.m_logical_window_id) == selected_before);
        VERIFY(registry.host_count() == host_count_before);
        VERIFY(model.lifecycle_counts().live_tab_count == live_count_before);

        search_and_choose(QStringLiteral("Search fixture stale target"), stale_target, false, false, true);
        auto const* unchanged_source = model.tab(source_id.value());
        VERIFY(unchanged_source && unchanged_source->parent_stack == searched_target);
        VERIFY(!model.stack(stale_target.value()));
        VERIFY(model.active_tab(window.m_logical_window_id) == active_before);
        VERIFY(model.selected_tab(window.m_logical_window_id) == selected_before);
        VERIFY(registry.host_count() == host_count_before);
        VERIFY(model.lifecycle_counts().live_tab_count == live_count_before);

        auto returned = model.move_items({ WebView::ModelItemId::tab(source_id.value()) }, window.m_logical_window_id, original_parent, original_index.value());
        VERIFY(!returned.is_error());
        VERIFY(model.children(window.m_logical_window_id, searched_target.value()).is_empty());
        for (auto it = temporary_stacks.rbegin(); it != temporary_stacks.rend(); ++it) {
            if (!model.stack(*it))
                continue;
            auto removed = model.ungroup_stack(*it);
            VERIFY(!removed.is_error());
        }
        window.persist_stack_mutation();
        VERIFY(model.children(window.m_logical_window_id, original_parent) == original_siblings);
        VERIFY(model.active_tab(window.m_logical_window_id) == active_before);
        VERIFY(model.selected_tab(window.m_logical_window_id) == selected_before);
        VERIFY(registry.host_count() == host_count_before);
        VERIFY(model.lifecycle_counts().live_tab_count == live_count_before);
    }

    static void save_screenshots(BrowserWindow& window)
    {
        auto directory = qEnvironmentVariable("LADYBIRD_TAB_HARNESS_SCREENSHOT_DIR");
        if (directory.isEmpty())
            return;
        VERIFY(QDir().mkpath(directory));
        auto save_widget = [&](QWidget& widget, QString const& filename) {
            QImage image(max(widget.width(), 1), max(widget.height(), 1), QImage::Format_ARGB32_Premultiplied);
            QPainter painter(&image);
            widget.render(&painter);
            painter.end();
            VERIFY(image.save(QDir(directory).filePath(filename)));
        };
        save_widget(window, "browser-window.png");
        save_widget(window.m_tabs_container->tab_strip(), "tab-stack-strip.png");
        save_widget(window.m_tabs_container->tab_strip().primary_strip(), "primary-strip.png");
        save_widget(window.m_tabs_container->tab_strip().secondary_strip(), "secondary-strip.png");

        auto current = window.m_tabs_container->current_tab_id();
        VERIFY(current.has_value());
        QTimer::singleShot(0, &window, [&] {
            auto& menu = active_menu();
            save_widget(menu, "tab-context-menu.png");
            menu.close();
        });
        window.show_model_item_context_menu(WebView::ModelItemId::tab(current.value()), window.mapToGlobal(QPoint { 80, 80 }));
    }
};

}

ErrorOr<int> ladybird_main(Main::Arguments arguments)
{
    QCoreApplication::setAttribute(Qt::AA_DontCreateNativeWidgetSiblings);
    auto application = TRY(Ladybird::Application::create(arguments));
    if (application->should_exit_after_profile_coordination())
        return Error::from_string_literal("Browser profile unexpectedly coordinated to another process");
    Ladybird::ChromeStyle::install_application_style();
    Ladybird::SystemAppearance::the().apply_interface_theme(Ladybird::Application::settings().appearance().interface_theme);

    auto* window = application->restore_previous_session(application->configuration_for_new_window());
    if (!window)
        return Error::from_string_literal("No seeded session window was restored");
    Ladybird::log_harness_stage("restore_previous_session returned; waiting for current host");
    auto started = std::chrono::steady_clock::now();
    auto* readiness_timer = new QTimer(window);
    readiness_timer->setInterval(25);
    QObject::connect(readiness_timer, &QTimer::timeout, window, [window, readiness_timer, started, readiness_ticks = size_t { 0 }]() mutable {
        ++readiness_ticks;
        QApplication::processEvents();
        if (auto* current_tab = window->current_tab(); current_tab && current_tab->is_loaded()) {
            readiness_timer->stop();
            QApplication::processEvents();
            window->ensurePolished();
            Ladybird::log_harness_stage("readiness complete; invoking BrowserWindow harness");
            Ladybird::BrowserWindowTabTestHarness::run(*window);
            QCoreApplication::exit(0);
            return;
        }
        if (readiness_ticks % 200 == 0)
            Ladybird::log_harness_iteration("waiting for restored host", readiness_ticks);
        if (std::chrono::steady_clock::now() - started > std::chrono::seconds(45))
            VERIFY_NOT_REACHED();
    });
    readiness_timer->start();
    return application->execute();
}
