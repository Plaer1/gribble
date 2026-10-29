/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/QuickSort.h>
#include <AK/ScopeGuard.h>
#include <LibMain/Main.h>
#include <LibURL/Parser.h>
#include <LibWebView/Application.h>
#include <LibWebView/BookmarkStore.h>
#include <LibWebView/TabModel.h>
#include <LibWebView/TabModelSnapshot.h>
#include <UI/Qt/Application.h>
#include <UI/Qt/BrowserWindow.h>
#include <UI/Qt/ChromeStyle.h>
#include <UI/Qt/StringUtils.h>
#include <UI/Qt/SystemAppearance.h>
#include <UI/Qt/TabStripView.h>

#include <QAction>
#include <QApplication>
#include <QDir>
#include <QImage>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QScrollBar>
#include <QTimer>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <thread>

namespace Ladybird {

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
        if (!stack_id.has_value()) {
            auto candidate = window.m_tabs_container->id_at_index(1);
            VERIFY(candidate.has_value());
            auto created = window.create_stack_for_tab(*candidate, "Harness stack"_string);
            VERIFY(!created.is_error());
            stack_id = created.release_value();
        }
        VERIFY(stack_id.has_value());
        log_harness_stage("resolved test stack");

        window.m_tabs_container->set_mode(TabStackStrip::Mode::Horizontal);
        auto stack_leaf = first_leaf(model, *stack_id);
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

        report_percentiles("horizontal root strip scroll/repaint"sv, primary_scroll, 16.7, 33.3);
        report_percentiles("horizontal secondary stack scroll/repaint"sv, secondary_scroll, 16.7, 33.3);
        report_percentiles("vertical tree scroll/repaint"sv, vertical_scroll, 16.7, 33.3);
        report_percentiles("stack collapse/expand"sv, collapse_times, 100.0, {});
        outln("PASS: production BrowserWindow restored 3,000 logical leaves with one initial host; an ordinary background stack tab added one non-selected live host, and a foreground stack tab added another. Measurements are event/render work, not display vsync FPS.");
    }

private:
    using Clock = std::chrono::steady_clock;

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
        auto pair = visible_dormant_siblings(primary, model);
        TabStripView* row = &primary;
        if (!pair.has_value()) {
            pair = visible_dormant_siblings(secondary, model);
            row = &secondary;
        }
        VERIFY(pair.has_value());
        auto source = pair.value()[0];
        auto target = pair.value()[1];
        auto source_position = visible_position_of(*row, source);
        auto target_position = visible_position_of(*row, target);
        VERIFY(source_position.has_value() && target_position.has_value());

        auto source_record = model.tab(source.value);
        auto target_record = model.tab(target.value);
        VERIFY(source_record && target_record);
        VERIFY(source_record->lifecycle == WebView::TabLifecycle::Dormant && target_record->lifecycle == WebView::TabLifecycle::Dormant);
        VERIFY(!source_record->pinned && !target_record->pinned);
        auto source_parent = source_record->parent_stack;
        auto old_active = model.active_tab(window.m_logical_window_id);
        auto old_host_count = registry.host_count();
        auto old_live_count = model.lifecycle_counts().live_tab_count;
        auto old_siblings = model.children(window.m_logical_window_id, source_parent);
        auto target_index = old_siblings.find_first_index(target);
        VERIFY(old_siblings.find_first_index(source).has_value() && target_index.has_value());

        auto target_rect = row->item_rect_global(target);
        VERIFY(target_rect.has_value());
        auto destination_global = QPoint { target_rect->left() + target_rect->width() * 3 / 4, target_rect->center().y() };
        auto source_global = row->viewport()->mapToGlobal(source_position.value());
        log_harness_stage("dormant drag: sending press");
        QMouseEvent press(QEvent::MouseButtonPress, QPointF(source_position.value()), QPointF(source_position.value()), QPointF(source_global), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(row->viewport(), &press);
        log_harness_stage("dormant drag: sending move");
        auto destination_local = row->viewport()->mapFromGlobal(destination_global);
        QMouseEvent move(QEvent::MouseMove, QPointF(destination_local), QPointF(destination_local), QPointF(destination_global), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(row->viewport(), &move);
        log_harness_stage("dormant drag: sending release");
        QMouseEvent release(QEvent::MouseButtonRelease, QPointF(destination_local), QPointF(destination_local), QPointF(destination_global), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(row->viewport(), &release);
        log_harness_stage("dormant drag: release returned");

        auto new_siblings = model.children(window.m_logical_window_id, source_parent);
        auto expected_destination = target_index.value() + 1;
        auto source_index = old_siblings.find_first_index(source).value();
        if (source_index < target_index.value())
            --expected_destination;
        VERIFY(expected_destination < new_siblings.size());
        VERIFY(new_siblings[expected_destination] == source);
        VERIFY(model.tab(source.value)->lifecycle == WebView::TabLifecycle::Dormant);
        VERIFY(model.tab(target.value)->lifecycle == WebView::TabLifecycle::Dormant);
        VERIFY(model.active_tab(window.m_logical_window_id) == old_active);
        VERIFY(registry.host_count() == old_host_count);
        VERIFY(model.lifecycle_counts().live_tab_count == old_live_count);
        outln("PASS: dragging a dormant tab reordered siblings without activation or host creation.");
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

    static bool activate_bookmark_folder_action(BrowserWindow& origin, StringView folder_id, WebView::BookmarkFolderStackOpenMode mode, BrowserWindow* make_active_after_menu_open = nullptr)
    {
        auto* current_tab = origin.current_tab();
        if (!current_tab)
            return false;
        auto target_id = qstring_from_ak_string(folder_id);
        QMenu* folder_menu = nullptr;
        for (auto* action : current_tab->bookmarks_bar().actions()) {
            if (action->property("id").toString() == target_id) {
                folder_menu = action->menu();
                break;
            }
            if (auto* submenu = action->menu()) {
                if (auto* nested = find_folder_submenu(*submenu, target_id)) {
                    folder_menu = nested;
                    break;
                }
            }
        }
        if (!folder_menu)
            return false;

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
        outln("PASS: BrowserWindow bookmark-stack dispatch preserved existing live hosts; nested duplicates, empty folders, 420-leaf background and foreground imports matched ordered model metadata.");
    }

    static void wait_for_live_pages_to_settle(BrowserWindow& window)
    {
        constexpr auto idle_interval = std::chrono::milliseconds(250);
        constexpr auto maximum_wait = std::chrono::seconds(15);
        auto const deadline = Clock::now() + maximum_wait;
        Optional<Clock::time_point> idle_since;
        log_harness_stage("waiting for materialized pages to finish loading and reach a 250ms idle interval before scroll measurements");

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
                log_harness_stage("live pages settled; starting steady-state scroll measurements");
                return;
            }

            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }

        log_harness_stage("timed out waiting for live page load/idle gate before scroll measurements");
        VERIFY_NOT_REACHED();
    }

    static Vector<double> measure_scroll_repaint(TabStripView& view, TabStripView::Axis axis, size_t count)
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
