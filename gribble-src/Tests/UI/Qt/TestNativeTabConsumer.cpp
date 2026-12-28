/*
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Native UI consumer fixture. The integration patch registers this as a
 * manually invoked, temporary-profile browser check.
 */

#include <AK/Format.h>
#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/QuickSort.h>
#include <AK/Vector.h>
#include <LibMain/Main.h>
#include <LibURL/Parser.h>
#include <LibWebCommon/WebView/Utilities.h>
#include <LibWebView/TabModelSnapshot.h>
#include <UI/Qt/Application.h>
#include <UI/Qt/Bookmarks.h>
#include <UI/Qt/BookmarksBar.h>
#include <UI/Qt/BookmarkStore.h>
#include <UI/Qt/BrowserWindow.h>
#include <UI/Qt/ChromeStyle.h>
#include <UI/Qt/RadialMenuWidget.h>
#include <UI/Qt/SessionStore.h>
#include <UI/Qt/StringUtils.h>
#include <UI/Qt/SystemAppearance.h>
#include <UI/Qt/Tab.h>
#include <UI/Qt/TabBar.h>
#include <UI/Qt/TabStripView.h>
#include <UI/Qt/TabStackStrip.h>

#include <QAction>
#include <QApplication>
#include <QCoreApplication>
#include <QDialog>
#include <QElapsedTimer>
#include <QKeyEvent>
#include <QEventLoop>
#include <QLayout>
#include <QMenu>
#include <QMouseEvent>
#include <QTimer>
#include <QWheelEvent>
#include <QScrollBar>

#include <chrono>
#include <cstdio>

#include <fstream>
#include <iterator>
#include <string>

using namespace Ladybird;

static void log_fixture_phase(QElapsedTimer const& clock, StringView phase)
{
    outln(stderr, "[native-tab-consumer-phase] {} elapsed_ms={}", phase, clock.elapsed());
    fflush(stderr);
}

static bool invoke_bookmark_folder_stack_context_action(BrowserWindow& window, BookmarkItem const& folder, QString const& label, QElapsedTimer const& phase_clock)
{
    QEventLoop action_loop;
    bool triggered = false;
    Optional<BookmarkItem const&> selected_folder { folder };
    Optional<String const&> target_folder_id { folder.id };
    log_fixture_phase(phase_clock, "before-context-menu-open"sv);
    window.bookmarks_bar().show_context_menu(window.mapToGlobal(QPoint { 16, 16 }), selected_folder, target_folder_id, {});
    log_fixture_phase(phase_clock, "context-menu-open-scheduled"sv);
    QTimer::singleShot(0, &action_loop, [&] {
        auto* native_menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        if (!native_menu) {
            log_fixture_phase(phase_clock, "context-menu-not-visible"sv);
            action_loop.exit(1);
            return;
        }
        log_fixture_phase(phase_clock, "context-menu-visible"sv);
        auto const& selected_target = window.bookmarks_bar().selected_bookmark_menu_target_folder_id();
        if (window.bookmarks_bar().selected_bookmark_menu_item_id() != folder.id
            || !selected_target.has_value() || selected_target.value() != folder.id) {
            native_menu->close();
            action_loop.exit(1);
            return;
        }

        QAction* foreground_action = nullptr;
        QAction* background_action = nullptr;
        for (auto* action : native_menu->actions()) {
            if (action->text() == QStringLiteral("Open Folder as Tab Stack"))
                foreground_action = action;
            else if (action->text() == QStringLiteral("Open Folder as Background Tab Stack"))
                background_action = action;
        }
        if (!foreground_action || !background_action) {
            native_menu->close();
            action_loop.exit(1);
            return;
        }

        auto* selected_action = foreground_action->text() == label ? foreground_action : background_action;
        if (selected_action->text() != label) {
            native_menu->close();
            action_loop.exit(1);
            return;
        }
        log_fixture_phase(phase_clock, "action-trigger-begin-import-synchronous"sv);
        selected_action->trigger();
        log_fixture_phase(phase_clock, "action-trigger-returned-import-finished"sv);
        native_menu->close();
        log_fixture_phase(phase_clock, "context-menu-closed"sv);
        triggered = true;
        action_loop.quit();
    });
    log_fixture_phase(phase_clock, "nested-action-loop-begin"sv);
    action_loop.exec();
    log_fixture_phase(phase_clock, "nested-action-loop-returned"sv);
    return triggered;
}

static URL::URL parse_url(StringView text)
{
    auto parsed = URL::Parser::basic_parse(text);
    VERIFY(parsed.has_value());
    return parsed.release_value();
}

static void fail_fixture(StringView message)
{
    warnln("Native tab consumer fixture failed: {}", message);
    QCoreApplication::exit(1);
}

static ErrorOr<String> canonical_stack_snapshot(BrowserWindow& window)
{
    auto window_id = window.session_window_id();
    if (!window_id.has_value())
        return Error::from_string_literal("Browser window has no persisted identity");

    auto snapshot = TRY(WebView::TabModelSnapshot::capture(window.session().tab_model(), window_id.value()));
    Vector<WebView::LogicalTabIdentity> identities;
    identities.ensure_capacity(snapshot.tabs.size());
    for (auto const& tab : snapshot.tabs) {
        auto identity = TRY(window.session().logical_tab_identity(tab.record.id));
        if (!identity.has_value())
            return Error::from_string_literal("A restored tab has no persisted incarnation");
        identities.append(*identity);
    }
    auto stack_snapshot = TRY(WebView::TabModelStackSnapshot::from_snapshot(snapshot, identities));
    return stack_snapshot.encode();
}

static ErrorOr<void> save_tree_receipt(StringView path, StringView contents)
{
    std::ofstream output(std::string(path.characters_without_null_termination(), path.length()), std::ios::binary | std::ios::trunc);
    if (!output)
        return Error::from_string_literal("Unable to create nested-tree receipt");
    output.write(contents.characters_without_null_termination(), static_cast<std::streamsize>(contents.length()));
    if (!output)
        return Error::from_string_literal("Unable to write nested-tree receipt");
    return {};
}

static ErrorOr<String> load_tree_receipt(StringView path)
{
    std::ifstream input(std::string(path.characters_without_null_termination(), path.length()), std::ios::binary);
    if (!input)
        return Error::from_string_literal("Unable to open nested-tree receipt");
    std::string contents((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    return String::from_utf8(StringView { contents.data(), contents.size() });
}

static ErrorOr<Vector<BookmarkItem::Bookmark>> make_bookmarks(StringView base_url, StringView route, size_t count, StringView title_prefix)
{
    Vector<BookmarkItem::Bookmark> bookmarks;
    bookmarks.ensure_capacity(count);
    for (size_t index = 0; index < count; ++index) {
        auto url = parse_url(MUST(String::formatted("{}/{}/{}", base_url, route, index)));
        bookmarks.append({
            .url = move(url),
            .title = MUST(String::formatted("{} {}", title_prefix, index)),
            .favicon_hash = {},
        });
    }
    return bookmarks;
}

static Optional<WebView::StackId> root_stack_named(WebView::TabModel const& model, WebView::SessionWindowId window_id, StringView name)
{
    for (auto item : model.children(window_id)) {
        if (item.kind != WebView::ModelItemId::Kind::Stack)
            continue;
        auto id = WebView::StackId { item.value };
        auto const* stack = model.stack(id);
        if (stack && stack->name == name)
            return id;
    }
    return {};
}

static JsonObject bookmark_leaf_json(String id, String url, String title)
{
    JsonObject object;
    object.set("id"sv, move(id));
    object.set("type"sv, "bookmark"sv);
    object.set("url"sv, move(url));
    object.set("title"sv, move(title));
    return object;
}

static JsonObject bookmark_folder_json(String id, String title, JsonArray children)
{
    JsonObject object;
    object.set("id"sv, move(id));
    object.set("type"sv, "folder"sv);
    object.set("title"sv, move(title));
    object.set("children"sv, move(children));
    return object;
}

static Optional<String> find_folder_id(Vector<BookmarkItem> const& items, StringView title)
{
    for (auto const& item : items) {
        if (!item.is_folder())
            continue;
        if (item.folder().title.has_value() && item.folder().title.value() == title)
            return item.id;
        if (auto found = find_folder_id(item.folder().children, title); found.has_value())
            return found;
    }
    return {};
}

static bool leaf_stack_matches(WebView::TabModel const& model, WebView::SessionWindowId window_id, WebView::StackId stack_id, size_t count, StringView base_url, StringView route, StringView title_prefix, bool check_leaf_titles = true)
{
    auto children = model.children(window_id, stack_id);
    if (children.size() != count)
        return false;
    for (size_t index = 0; index < count; ++index) {
        if (children[index].kind != WebView::ModelItemId::Kind::Tab)
            return false;
        auto const* tab = model.tab(WebView::SessionTabId { children[index].value });
        if (!tab || tab->parent_stack != stack_id
            || tab->url.serialize() != MUST(String::formatted("{}/{}/{}", base_url, route, index))
            || (check_leaf_titles && tab->title != MUST(String::formatted("{} {}", title_prefix, index))))
            return false;
    }
    return true;
}

static bool nested_tree_matches(WebView::TabModel const& model, WebView::SessionWindowId window_id, StringView base_url, bool check_leaf_titles = true)
{
    auto nested_parent = root_stack_named(model, window_id, "Nested 3,000-leaf parent"sv);
    auto imported_100 = root_stack_named(model, window_id, "Nested 100-leaf child"sv);
    auto imported_1000 = root_stack_named(model, window_id, "Nested 1,000-leaf child"sv);
    if (!nested_parent.has_value() || !imported_100.has_value() || !imported_1000.has_value())
        return false;
    if (!leaf_stack_matches(model, window_id, imported_100.value(), 100, base_url, "nested/100"sv, "Nested 100 leaf"sv, check_leaf_titles)
        || !leaf_stack_matches(model, window_id, imported_1000.value(), 1000, base_url, "nested/1000"sv, "Nested 1,000 leaf"sv, check_leaf_titles))
        return false;

    auto parent_children = model.children(window_id, nested_parent.value());
    if (parent_children.size() != 1902 || parent_children[0].kind != WebView::ModelItemId::Kind::Stack || parent_children[1].kind != WebView::ModelItemId::Kind::Stack)
        return false;
    auto* nested_100 = model.stack(WebView::StackId { parent_children[0].value });
    auto* nested_1000 = model.stack(WebView::StackId { parent_children[1].value });
    if (!nested_100 || !nested_1000 || nested_100->parent_stack != nested_parent || nested_1000->parent_stack != nested_parent
        || nested_100->name != "Nested 100-leaf child"sv || nested_1000->name != "Nested 1,000-leaf child"sv)
        return false;
    if (!leaf_stack_matches(model, window_id, nested_100->id, 100, base_url, "nested/100"sv, "Nested 100 leaf"sv, check_leaf_titles)
        || !leaf_stack_matches(model, window_id, nested_1000->id, 1000, base_url, "nested/1000"sv, "Nested 1,000 leaf"sv, check_leaf_titles))
        return false;
    for (size_t index = 0; index < 1900; ++index) {
        if (parent_children[index + 2].kind != WebView::ModelItemId::Kind::Tab)
            return false;
        auto const* tab = model.tab(WebView::SessionTabId { parent_children[index + 2].value });
        if (!tab || tab->parent_stack != nested_parent.value()
            || tab->url.serialize() != MUST(String::formatted("{}/nested/direct/{}", base_url, index))
            || (check_leaf_titles && tab->title != MUST(String::formatted("Nested direct leaf {}", index))))
            return false;
    }
    return true;
}

static u64 wall_clock_timestamp_ns()
{
    return static_cast<u64>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
}

static void log_import_memory_marker(StringView marker)
{
    std::printf("NATIVE_TAB_IMPORT_MEMORY %.*s timestamp_ns=%llu\n",
        static_cast<int>(marker.length()), marker.characters_without_null_termination(), static_cast<unsigned long long>(wall_clock_timestamp_ns()));
    std::fflush(stdout);
}

static bool measure_visible_native_stack_interactions(BrowserWindow& window, WebView::TabModel& model, WebView::SessionWindowId window_id)
{
    auto stack_id = root_stack_named(model, window_id, "Native stack scale fixture"sv);
    if (!stack_id.has_value())
        return false;

    auto& stack_strip = window.tab_widget().tab_strip();
    stack_strip.show_compact_stack_popup(stack_id.value());
    auto* view = stack_strip.compact_stack_popup_strip();
    if (!view || !view->isVisible())
        return false;

    // The actual native compact-stack popup virtualizes the 3,000 rows. Use its real horizontal wheel handler while
    // leaving the selected page, model topology, and every dormant tab untouched.
    view->set_projection(TabStripView::Axis::Horizontal, stack_id.value(), true);
    view->ensurePolished();
    QApplication::processEvents();
    auto* scroll_bar = view->horizontalScrollBar();
    if (view->projection_count() != 3000 || scroll_bar->maximum() < 40)
        return false;
    scroll_bar->setValue(scroll_bar->maximum() / 2);
    QApplication::processEvents();

    auto original_revision = model.revision();
    auto original_active = model.active_tab(window_id);
    auto original_selected = model.selected_tab(window_id);
    auto* original_current_tab = window.current_tab();
    if (!original_current_tab || !original_active.has_value() || !original_selected.has_value())
        return false;

    constexpr size_t interaction_count = 30;
    Vector<u64> durations_ns;
    durations_ns.ensure_capacity(interaction_count);
    std::printf("NATIVE_TAB_INTERACTION_MEMORY baseline timestamp_ns=%llu\n", static_cast<unsigned long long>(wall_clock_timestamp_ns()));
    std::fflush(stdout);

    for (size_t index = 0; index < interaction_count; ++index) {
        auto delta_pixels = (index % 2 == 0) ? 20 : -20;
        auto before = scroll_bar->value();
        auto expected = clamp(before - delta_pixels, 0, scroll_bar->maximum());
        auto local_position = QPointF(view->viewport()->rect().center());
        auto global_position = QPointF(view->viewport()->mapToGlobal(local_position.toPoint()));
        QWheelEvent event(local_position, global_position, QPoint { delta_pixels, 0 }, QPoint {}, Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
        QElapsedTimer timer;
        timer.start();
        QApplication::sendEvent(view->viewport(), &event);
        QApplication::processEvents();
        auto elapsed_ns = static_cast<u64>(timer.nsecsElapsed());
        auto actual = scroll_bar->value();
        auto visible_range = view->visible_range();
        auto painted_rows = view->last_painted_count();
        durations_ns.append(elapsed_ns);
        outln("[native-tab-ui-interaction] index={} kind=visible-stack-horizontal-wheel elapsed_ns={} before={} delta_px={} expected={} actual={} projected_rows={} painted_rows={}",
            index, elapsed_ns, before, delta_pixels, expected, actual, view->projection_count(), painted_rows);
        if (!event.isAccepted() || actual != expected || view->projection_count() != 3000
            || painted_rows == 0 || painted_rows > visible_range.end - visible_range.first + 2
            || model.revision() != original_revision)
            return false;
    }

    auto current_active = model.active_tab(window_id);
    auto current_selected = model.selected_tab(window_id);
    auto const& counts = model.lifecycle_counts();
    bool selection_unchanged = window.current_tab() == original_current_tab
        && current_active.has_value() && current_active == original_active
        && current_selected.has_value() && current_selected == original_selected;
    if (!selection_unchanged || model.revision() != original_revision || counts.dormant_tab_count != 3000)
        return false;

    quick_sort(durations_ns);
    auto median_ns = (durations_ns[14] + durations_ns[15]) / 2;
    auto p95_ns = durations_ns[28];
    auto maximum_ns = durations_ns.last();
    std::printf("NATIVE_TAB_INTERACTION_MEMORY end timestamp_ns=%llu\n", static_cast<unsigned long long>(wall_clock_timestamp_ns()));
    std::fflush(stdout);
    outln("PASS: 30 visible native stack-list wheel interactions preserved exact scroll results, selection, model revision, and 3,000 dormant rows; latency_ns median={} p95={} max={}", median_ns, p95_ns, maximum_ns);
    stack_strip.close_compact_stack_popup();
    QApplication::processEvents();
    return true;
}

static ErrorOr<int> exercise_window_recovery(Application& application, bool restore, StringView base_url)
{
    Application::settings().set_restore_previous_session(true);
    WebView::StackId outer { 401 };
    WebView::StackId inner { 402 };
    BrowserWindow* tiled = nullptr;
    BrowserWindow* second = nullptr;
    if (restore) {
        if (!application.restore_previous_session(application.configuration_for_new_window()))
            return Error::from_string_literal("The copied session restored no windows");
        for (auto* widget : QApplication::topLevelWidgets()) {
            auto* window = as_if<BrowserWindow>(widget);
            if (!window)
                continue;
            if (window->tab_count() == 3 && !tiled)
                tiled = window;
            else if (window->tab_count() == 1 && !second)
                second = window;
            else
                return Error::from_string_literal("Unexpected restored window or tab count");
        }
    } else {
        Vector<URL::URL> urls;
        for (size_t i = 0; i < 3; ++i)
            urls.append(parse_url(MUST(String::formatted("{}/window-tile/{}", base_url, i))));
        tiled = &application.new_window(urls, {}, BrowserWindow::IsPopupWindow::No, WebView::IsPrivate::No, {}, ShowWindow::Yes);
        Vector<URL::URL> other_urls;
        other_urls.append(parse_url(MUST(String::formatted("{}/ordinary-background", base_url))));
        second = &application.new_window(other_urls, {}, BrowserWindow::IsPopupWindow::No, WebView::IsPrivate::No, {}, ShowWindow::Yes);
    }
    if (!tiled || !second || tiled->tab_count() != 3 || second->tab_count() != 1)
        return Error::from_string_literal("Expected two windows containing three tabs and one tab");

    auto& model = tiled->session().tab_model();
    auto window_id = tiled->session_window_id().value();
    Vector<WebView::SessionTabId> ids;
    tiled->for_each_tab([&](Tab& tab) { ids.append(tab.logical_tab_id()); });
    if (!restore) {
        tiled->raise();
        tiled->activateWindow();
        QCoreApplication::processEvents();
        auto& tabs = tiled->tab_widget();
        auto* pinned = tiled->tab_at(0);
        auto* peer = tiled->tab_at(1);
        for (auto vertical : { true, false }) {
            tabs.set_vertical_tabs_enabled(vertical);
            tiled->pin_tab(*pinned);
            for (auto orientation : { Qt::Horizontal, Qt::Vertical }) {
                VERIFY(tabs.add_tab_to_tile_group(*peer, orientation, pinned));
                QCoreApplication::processEvents();
                VERIFY(tabs.focused_tile_tab_id() == peer->session_tab_id());
                VERIFY(pinned->is_pinned() && pinned->logical_tab_id() == ids[0]);
                VERIFY(tabs.visible_tile_tab_ids().size() == 2);
                // A constrained native stack used to collapse the entire row to its minimum height.
                auto const& view = pinned->view();
                outln("Tile {}x{} focused {} pinned {}", view.width(), view.height(), tabs.focused_tile_tab_id().value(), pinned->logical_tab_id());
                VERIFY(view.height() > tiled->height() / (orientation == Qt::Horizontal ? 2 : 5));
                tabs.set_current_tab(pinned);
                VERIFY(tabs.focused_tile_tab_id() == pinned->session_tab_id());
                VERIFY(tabs.untile_tab(*peer));
                VERIFY(tabs.visible_tile_tab_ids().is_empty());
            }
            tiled->unpin_tab(*pinned);
            VERIFY(!pinned->is_pinned());
        }
        QCoreApplication::processEvents();
        auto& stack_strip = tiled->tab_widget().tab_strip();
        auto& strip = stack_strip.primary_strip();
        for (auto id : ids) {
            if (stack_strip.selected_tab_ids().contains_slow(id))
                continue;
            auto rect = strip.item_rect_global(WebView::ModelItemId::tab(id));
            if (!rect.has_value())
                return Error::from_string_literal("A tab row was absent from the native strip");
            QPointF global = rect->center();
            auto* viewport = strip.viewport();
            QPointF local = viewport->mapFromGlobal(global.toPoint());
            QMouseEvent press(QEvent::MouseButtonPress, local, global, Qt::LeftButton, Qt::LeftButton, Qt::ControlModifier);
            QApplication::sendEvent(viewport, &press);
            QMouseEvent release(QEvent::MouseButtonRelease, local, global, Qt::LeftButton, Qt::NoButton, Qt::ControlModifier);
            QApplication::sendEvent(viewport, &release);
        }
        auto selected = stack_strip.selected_tab_ids();
        if (selected.size() != 3)
            return Error::from_string_literal("Ctrl-click did not select all three native tabs");
        TRY(model.create_stack({ .id = outer, .window_id = window_id, .name = "Outer"_string }));
        TRY(model.create_stack_with_tabs({ .id = inner, .window_id = window_id, .name = "Inner"_string }, { ids[0], ids[1] }));
        TRY(model.move_items({ WebView::ModelItemId::stack(inner) }, window_id, outer, 0));
        if (!tiled->tab_widget().tile_tabs_evenly(selected, ids[0]))
            return Error::from_string_literal("Failed to tile the three selected tab IDs");
    }
    auto const* nested = model.stack(inner);
    auto visible = tiled->tab_widget().visible_tile_tab_ids();
    if (!nested || nested->parent_stack != outer || model.children(window_id, inner).size() != 2 || visible.size() != 3)
        return Error::from_string_literal("Missing nested stack or tiled hosts");
    for (auto id : ids) {
        if (!visible.contains_slow(id))
            return Error::from_string_literal("A restored tile references a different tab");
    }
    if (restore && tiled->session().consecutive_unclean_exits() == 0)
        return Error::from_string_literal("The copied session was not processed as an unclean exit");
    QTimer poll;
    QElapsedTimer deadline;
    deadline.start();
    QObject::connect(&poll, &QTimer::timeout, [&] {
        if (deadline.elapsed() > 30000) {
            warnln("Timed out loading the four fixture documents");
            QCoreApplication::exit(1);
            return;
        }
        QStringList titles;
        tiled->for_each_tab([&](Tab& tab) {
            if (tab.is_loaded())
                titles.append(tab.title());
        });
        for (int i = 0; i < 3; ++i) {
            if (!titles.contains(QStringLiteral("Window tile %1").arg(i)))
                return;
        }
        if (second->current_tab()->title() != QStringLiteral("Ordinary background tab"))
            return;
        poll.stop();
        tiled->session().flush_dirty_state();
        outln("PASS: {} two windows, a nested stack and three tiled tabs.", restore ? "restored"sv : "created"sv);
        application.quit();
    });
    poll.start(50);
    return application.execute();
}

static ErrorOr<int> exercise_chrome_geometry(Application& application)
{
    ChromeStyle::install_application_style();
    auto new_tab_url = parse_url("about:newtab"sv);
    Vector<URL::URL> initial_urls { new_tab_url, URL::about_blank(), URL::about_blank() };
    auto& window = application.new_window(initial_urls, {}, BrowserWindow::IsPopupWindow::No, WebView::IsPrivate::No, {}, ShowWindow::Yes);
    auto& tabs = window.tab_widget();
    auto* row = tabs.findChild<QWidget*>(QStringLiteral("LadybirdTabStrip"));
    auto* plus = tabs.findChild<QWidget*>(QStringLiteral("LadybirdNewTabButton"));
    auto* bookmarks = tabs.findChild<BookmarksBarContainer*>(QStringLiteral("LadybirdBookmarksBarContainer"));
    if (!row || !plus || !bookmarks)
        return Error::from_string_literal("Missing chrome geometry fixture widgets");
    auto& primary = tabs.tab_strip().primary_strip();

    auto wait_for = [&](auto const& condition) {
        QElapsedTimer timer;
        timer.start();
        do {
            QEventLoop loop;
            QTimer::singleShot(20, &loop, &QEventLoop::quit);
            loop.exec();
            if (condition())
                return true;
        } while (timer.elapsed() < 5000);
        return false;
    };
    auto check_row = [&] {
        return wait_for([&] {
            if (!row->isVisible() || primary.parentWidget() != row || primary.projection_count() < 2)
                return false;
            auto viewport_right = primary.viewport()->mapTo(row, QPoint(primary.viewport()->width(), 0)).x();
            return primary.width() >= row->width() * 3 / 4
                && row->rect().contains(plus->geometry())
                && plus->geometry().left() >= viewport_right - 8
                && primary.visible_horizontal_content_end() >= primary.viewport()->width() - static_cast<int>(primary.projection_count());
        });
    };
    for (bool tabs_on_top : { false, true }) {
        tabs.set_tabs_on_top(tabs_on_top);
        for (int width : { 1000, 1250 }) {
            window.resize(width, 720);
            if (!check_row())
                return Error::from_string_literal("Horizontal chrome did not fill the resized row");
        }
    }
    tabs.set_vertical_tabs_enabled(true);
    tabs.set_vertical_tabs_enabled(false);
    if (!check_row())
        return Error::from_string_literal("Horizontal chrome geometry did not recover after vertical tabs");
    tabs.set_horizontal_tabs_at_bottom(true);
    if (!check_row())
        return Error::from_string_literal("Bottom horizontal chrome did not fill the row");
    tabs.set_horizontal_tabs_at_bottom(false);
    if (!check_row())
        return Error::from_string_literal("Top horizontal chrome geometry did not recover");

    auto* tab = window.current_tab();
    if (!tab || !wait_for([&] { return tab->is_loaded(); }))
        return Error::from_string_literal("Cannot check bookmarks against an unloaded tab");
    tab->navigate(new_tab_url);
    auto docked = [&] {
        auto* layout = bookmarks->parentWidget()->layout();
        return tab->url() == new_tab_url && bookmarks->isVisible() && layout->indexOf(bookmarks) >= 0
            && bookmarks->bar().width() == bookmarks->width() && bookmarks->width() >= row->width() - 2;
    };
    if (!wait_for(docked))
        return Error::from_string_literal("New tab did not dock a full-width bookmarks row");
    tab->navigate(URL::about_blank());
    if (!wait_for([&] {
            return tab->url() == URL::about_blank() && !bookmarks->isVisible() && bookmarks->parentWidget()->layout()->indexOf(bookmarks) < 0;
        }))
        return Error::from_string_literal("Bookmarks remained docked after leaving the new tab page");
    tab->navigate(new_tab_url);
    if (!wait_for(docked))
        return Error::from_string_literal("Returning to new tab did not restore bookmarks");
    outln("PASS: horizontal projection fills its row and new-tab-only bookmarks follow navigation.");
    return 0;
}

static ErrorOr<int> exercise_radial_modal_activation()
{
    QWidget owner;
    owner.resize(660, 480);
    owner.show();

    for (bool use_shortcut : { false, true }) {
        QMenu native_menu;
        auto* action = native_menu.addAction("Open dialog");
        Web::Interaction::RadialMenuConfiguration settings;
        settings.style = Web::Interaction::RadialMenuStyle::Web;
        settings.motion_enabled = false;
        settings.include_chrome_menus = !use_shortcut;
        Vector<RadialMenuWidget::Shortcut> shortcuts;
        if (use_shortcut) {
            shortcuts.append({
                .id = "dialog-test"_string,
                .kind = Web::Interaction::RadialEntryKind::URL,
                .label = "Open dialog"_string,
                .url = "https://example.invalid/"_string,
                .contexts = {},
                .children = {},
            });
        }

        QEventLoop activation_loop;
        bool widget_deleted_during_dispatch = false;
        size_t calls = 0;
        QPointer<RadialMenuWidget> popup;
        auto open_dialog = [&] {
            ++calls;
            QDialog dialog(&owner);
            QTimer::singleShot(0, &dialog, [&] {
                if (popup) {
                    delete popup.data();
                    widget_deleted_during_dispatch = !popup;
                }
                dialog.accept();
            });
            QTimer::singleShot(1000, &dialog, &QDialog::reject);
            dialog.exec();
        };
        QObject::connect(action, &QAction::triggered, &owner, open_dialog);
        bool payload_preserved = false;
        popup = new RadialMenuWidget(owner, native_menu, settings, move(shortcuts), {}, true,
            [&](QAction* activated_action) {
                activated_action->trigger();
                payload_preserved = activated_action == action;
                activation_loop.quit();
            },
            [&](RadialMenuWidget::Shortcut const& shortcut) {
                open_dialog();
                payload_preserved = shortcut.id == "dialog-test"sv;
                activation_loop.quit();
            },
            [] { });
        popup->open_at(owner.mapToGlobal(owner.rect().center()));
        if (!popup || !popup->is_open())
            return Error::from_string_literal("Could not open radial activation fixture");
        for (auto key : { Qt::Key_Down, Qt::Key_Return }) {
            QKeyEvent event { QEvent::KeyPress, key, Qt::NoModifier };
            QCoreApplication::sendEvent(popup, &event);
        }
        QTimer::singleShot(1500, &activation_loop, &QEventLoop::quit);
        activation_loop.exec();
        if (popup)
            delete popup.data();
        outln("radial shortcut={} calls={} deleted={} payload={}", use_shortcut, calls, widget_deleted_during_dispatch, payload_preserved);
        if (!widget_deleted_during_dispatch || calls != 1 || !payload_preserved)
            return Error::from_string_literal("Radial activation lost its callback or payload across modal deletion");
    }

    outln("PASS: radial native and shortcut actions survive modal deletion.");
    return 0;
}

ErrorOr<int> ladybird_main(Main::Arguments arguments)
{
    QCoreApplication::setAttribute(Qt::AA_DontCreateNativeWidgetSiblings);
    QElapsedTimer phase_clock;
    phase_clock.start();
    if (qEnvironmentVariable("NATIVE_TAB_FIXTURE_MODE") == QStringLiteral("radial-modal")) {
        QApplication application(arguments.argc, arguments.argv);
        WebView::platform_init();
        return exercise_radial_modal_activation();
    }
    auto application = TRY(Application::create(arguments));
    if (qEnvironmentVariable("NATIVE_TAB_FIXTURE_MODE") == QStringLiteral("chrome-geometry"))
        return exercise_chrome_geometry(*application);
    auto base_url = ak_string_from_qstring(qEnvironmentVariable("NATIVE_TAB_FIXTURE_BASE"));
    if (base_url.is_empty())
        return Error::from_string_literal("NATIVE_TAB_FIXTURE_BASE is required");

    auto fixture_mode = qEnvironmentVariable("NATIVE_TAB_FIXTURE_MODE", "baseline");
    if (fixture_mode == QStringLiteral("window-seed") || fixture_mode == QStringLiteral("window-restore"))
        return exercise_window_recovery(*application, fixture_mode == QStringLiteral("window-restore"), base_url.bytes_as_string_view());
    bool nested_seed = fixture_mode == QStringLiteral("nested-seed");
    bool nested_restore = fixture_mode == QStringLiteral("nested-restore");
    bool nested_mode = nested_seed || nested_restore;
    bool bulk_foreground = fixture_mode == QStringLiteral("bulk-foreground");
    bool bulk_mode = bulk_foreground || fixture_mode == QStringLiteral("bulk-background");
    bool stack_close_scope_mode = fixture_mode == QStringLiteral("stack-close-scope");
    if (fixture_mode != QStringLiteral("baseline") && !nested_mode && !bulk_mode && !stack_close_scope_mode)
        return Error::from_string_literal("Unknown native tab fixture mode");

    auto start_url = parse_url(MUST(String::formatted("{}/start", base_url)));
    auto ordinary_background_url = parse_url(MUST(String::formatted("{}/ordinary-background", base_url)));

    Optional<String> folder_id;
    Optional<String> nested_parent_id;
    Optional<String> nested_100_id;
    Optional<String> nested_1000_id;
    if (nested_seed) {
        auto& store = Application::bookmark_store();
        JsonArray parent_children;
        JsonArray nested_100_children;
        for (size_t index = 0; index < 100; ++index) {
            nested_100_children.must_append(bookmark_leaf_json(
                MUST(String::formatted("phase-nested-100-{}", index)),
                MUST(String::formatted("{}/nested/100/{}", base_url, index)),
                MUST(String::formatted("Nested 100 leaf {}", index))));
        }
        JsonArray nested_1000_children;
        for (size_t index = 0; index < 1000; ++index) {
            nested_1000_children.must_append(bookmark_leaf_json(
                MUST(String::formatted("phase-nested-1000-{}", index)),
                MUST(String::formatted("{}/nested/1000/{}", base_url, index)),
                MUST(String::formatted("Nested 1,000 leaf {}", index))));
        }
        parent_children.must_append(bookmark_folder_json("phase-nested-100-folder"_string, "Nested 100-leaf child"_string, move(nested_100_children)));
        parent_children.must_append(bookmark_folder_json("phase-nested-1000-folder"_string, "Nested 1,000-leaf child"_string, move(nested_1000_children)));
        for (size_t index = 0; index < 1900; ++index) {
            parent_children.must_append(bookmark_leaf_json(
                MUST(String::formatted("phase-nested-direct-{}", index)),
                MUST(String::formatted("{}/nested/direct/{}", base_url, index)),
                MUST(String::formatted("Nested direct leaf {}", index))));
        }
        JsonArray imported_items;
        imported_items.must_append(bookmark_folder_json("phase-nested-parent"_string, "Nested 3,000-leaf parent"_string, move(parent_children)));
        store.import_items(imported_items);
        nested_parent_id = find_folder_id(store.root_items(), "Nested 3,000-leaf parent"sv);
        nested_100_id = find_folder_id(store.root_items(), "Nested 100-leaf child"sv);
        nested_1000_id = find_folder_id(store.root_items(), "Nested 1,000-leaf child"sv);
        if (!nested_parent_id.has_value() || !nested_100_id.has_value() || !nested_1000_id.has_value())
            return Error::from_string_literal("Unable to seed nested bookmark fixture");
        Application::settings().set_restore_previous_session(true);
    } else if (!nested_restore && !stack_close_scope_mode) {
        folder_id = TRY(Application::bookmark_store().add_folder_with_bookmarks(
            "Native stack scale fixture"_string,
            TRY(make_bookmarks(base_url, "bulk"sv, 3000, "Bulk leaf"sv))));
    }

    ChromeStyle::install_application_style();
    SystemAppearance::the().apply_interface_theme(Application::settings().appearance().interface_theme);

    BrowserWindow* window_ptr = nullptr;
    if (nested_restore) {
        Application::settings().set_restore_previous_session(true);
        window_ptr = application->restore_previous_session(application->configuration_for_new_window());
        if (!window_ptr)
            return Error::from_string_literal("Native session restore returned no window");
    } else {
        Vector<URL::URL> initial_urls;
        initial_urls.append(start_url);
        window_ptr = &application->new_window(initial_urls, {}, BrowserWindow::IsPopupWindow::No, WebView::IsPrivate::No, {}, ShowWindow::Yes);
    }
    auto& window = *window_ptr;

    auto* timeout_timer = new QTimer(&window);
    timeout_timer->setSingleShot(true);
    QObject::connect(timeout_timer, &QTimer::timeout, &window, [] {
        fail_fixture("timed out waiting for actual normal and bulk tab operations"sv);
    });
    timeout_timer->start(60000);

    auto* poll_timer = new QTimer(&window);
    poll_timer->setInterval(10);
    bool ordinary_tab_started = false;
    bool bulk_import_started = false;
    Tab* original_tab = nullptr;
    Tab* ordinary_background_tab = nullptr;
    WebView::TabModel* observed_model = nullptr;
    Optional<WebView::TabModel::ChangeObserverId> observer_id;
    size_t structural_delta_count = 0;
    size_t inserted_item_count = 0;
    size_t removed_item_count = 0;
    size_t moved_item_count = 0;
    bool stack_close_scope_prepared = false;
    bool stack_close_requested = false;
    Optional<WebView::StackId> stack_close_scope_stack;
    Optional<WebView::SessionTabId> stack_close_previous_child;
    Optional<WebView::SessionTabId> stack_close_tail_child;
    Optional<WebView::SessionTabId> stack_close_following_root;

    QObject::connect(poll_timer, &QTimer::timeout, &window, [&] {
        if (stack_close_scope_mode) {
            if (!original_tab)
                original_tab = window.current_tab();
            if (!original_tab)
                return;
            if (!stack_close_scope_prepared
                && (!original_tab->is_loaded() || original_tab->view().is_loading() || original_tab->url() != start_url))
                return;

            if (!stack_close_scope_prepared) {
                auto owner_identity = window.session().logical_tab_identity(original_tab->logical_tab_id());
                if (owner_identity.is_error() || !owner_identity.value().has_value()) {
                    fail_fixture("the active owner tab has no native identity for the stack-close scenario"sv);
                    return;
                }
                Vector<BookmarkItem::Bookmark> bookmarks;
                for (auto index : { 1, 2 }) {
                    bookmarks.append({
                        .url = URL::about_blank(),
                        .title = MUST(String::formatted("Close scope child {}", index)),
                        .favicon_hash = {},
                    });
                }
                auto folder_result = Application::bookmark_store().add_folder_with_bookmarks("Close scope stack fixture"_string, move(bookmarks));
                if (folder_result.is_error()) {
                    fail_fixture("could not create the two-child stack-close fixture"sv);
                    return;
                }
                auto import_result = window.open_bookmark_folder_as_stack_from_dashboard(owner_identity.value().value(), folder_result.release_value(), false);
                if (import_result.is_error()) {
                    fail_fixture("could not import the two-child stack-close fixture"sv);
                    return;
                }
                auto following_root = window.try_new_tab_from_url(URL::about_blank(), Web::HTML::ActivateTab::No, BrowserWindow::TabLocation::end());
                if (!following_root) {
                    fail_fixture("could not create a root tab after the test stack"sv);
                    return;
                }
                stack_close_following_root = following_root->logical_tab_id();

                auto window_id = window.session_window_id();
                if (!window_id.has_value()) {
                    fail_fixture("the stack-close fixture window has no native session ID"sv);
                    return;
                }
                auto stack = root_stack_named(window.session().tab_model(), window_id.value(), "Close scope stack fixture"sv);
                if (!stack.has_value()) {
                    fail_fixture("the imported close-scope stack is missing from the native model"sv);
                    return;
                }
                auto children = window.session().tab_model().children(window_id.value(), stack.value());
                if (children.size() != 2 || children[0].kind != WebView::ModelItemId::Kind::Tab || children[1].kind != WebView::ModelItemId::Kind::Tab) {
                    fail_fixture("the close-scope stack does not contain its two expected direct children"sv);
                    return;
                }
                stack_close_scope_stack = stack.value();
                stack_close_previous_child = children[0].value;
                stack_close_tail_child = children[1].value;
                auto tail_index = window.tab_widget().index_of(stack_close_tail_child.value());
                auto root_index = window.tab_widget().index_of(stack_close_following_root.value());
                if (!tail_index.has_value() || !root_index.has_value() || tail_index.value() >= root_index.value()) {
                    fail_fixture("the active tail child is not ordered before the following root tab"sv);
                    return;
                }
                window.activate_tab(tail_index.value());
                stack_close_scope_prepared = true;
                return;
            }

            if (!stack_close_requested) {
                auto* current = window.current_tab();
                if (!current || current->logical_tab_id() != stack_close_tail_child.value() || !current->is_loaded() || current->view().is_loading())
                    return;
                auto tail_index = window.tab_widget().index_of(stack_close_tail_child.value());
                if (!tail_index.has_value()) {
                    fail_fixture("the active stack tail disappeared before close"sv);
                    return;
                }
                window.close_tab_without_keeping_it(tail_index.value());
                stack_close_requested = true;
                return;
            }

            auto* current = window.current_tab();
            if (!current)
                return;
            if (current->logical_tab_id() != stack_close_previous_child.value()) {
                if (current->is_loaded() && !current->view().is_loading())
                    fail_fixture("closing the active stack tail selected the following root instead of its previous sibling"sv);
                return;
            }
            if (!current->is_loaded() || current->view().is_loading())
                return;
            auto const* selected_record = window.session().tab_model().tab(current->logical_tab_id());
            auto window_id = window.session_window_id();
            if (!selected_record || selected_record->parent_stack != stack_close_scope_stack || !window_id.has_value()
                || window.tab_widget().tab_strip().shown_stack() != stack_close_scope_stack
                || !window.tab_widget().index_of(stack_close_following_root.value()).has_value()) {
                fail_fixture("closing the active stack tail moved selection to the following root instead of its previous sibling"sv);
                return;
            }
            timeout_timer->stop();
            outln("PASS: closing the active tail child kept selection and the secondary strip within its sibling stack.");
            QCoreApplication::exit(0);
            return;
        }
        if (!ordinary_tab_started) {
            original_tab = window.current_tab();
            if (!original_tab || !original_tab->is_loaded() || original_tab->view().is_loading()
                || original_tab->view().title().to_utf8() != "Native owner tab"sv)
                return;
            if (original_tab->url() != start_url)
                return;

            if (nested_restore) {
                poll_timer->stop();
                QTimer::singleShot(200, &window, [&] {
                    auto expected_path = ak_string_from_qstring(qEnvironmentVariable("NATIVE_TAB_FIXTURE_TREE_RECEIPT"));
                    auto expected = load_tree_receipt(expected_path.bytes_as_string_view());
                    auto actual = canonical_stack_snapshot(window);
                    auto const& model = window.session().tab_model();
                    auto counts = model.lifecycle_counts();
                    size_t loaded_hosts = 0;
                    for (int index = 0; index < window.tab_count(); ++index) {
                        auto* tab = window.tab_at(index);
                        if (tab && tab->is_loaded())
                            ++loaded_hosts;
                    }
                    bool snapshot_matches = !expected.is_error() && !actual.is_error() && expected.value() == actual.value();
                    auto restore_window_id = window.session_window_id();
                    bool window_present = restore_window_id.has_value();
                    bool tree_matches = window_present && nested_tree_matches(model, restore_window_id.value(), base_url.bytes_as_string_view(), false);
                    bool rows_match = model.tab_count() == 4102u;
                    bool stacks_match = model.stack_count() == 5u;
                    bool dormant_match = counts.dormant_tab_count == 4101u;
                    bool hosts_match = loaded_hosts == 1;
                    if (!snapshot_matches || !rows_match || !stacks_match || !dormant_match || !hosts_match || !window_present || !tree_matches) {
                        warnln("Nested restore diagnostics: expected_error={} actual_error={} snapshot_matches={} expected_bytes={} actual_bytes={} rows={}/4102 stacks={}/5 dormant={}/4101 loaded_hosts={}/1 window_present={} tree_matches={}",
                            expected.is_error(), actual.is_error(), snapshot_matches,
                            expected.is_error() ? 0 : expected.value().bytes_as_string_view().length(),
                            actual.is_error() ? 0 : actual.value().bytes_as_string_view().length(),
                            model.tab_count(), model.stack_count(), counts.dormant_tab_count, loaded_hosts, window_present, tree_matches);
                        if (!expected.is_error() && !actual.is_error() && !snapshot_matches) {
                            auto expected_bytes = expected.value().bytes_as_string_view();
                            auto actual_bytes = actual.value().bytes_as_string_view();
                            size_t first_difference = 0;
                            auto common_length = min(expected_bytes.length(), actual_bytes.length());
                            while (first_difference < common_length && expected_bytes[first_difference] == actual_bytes[first_difference])
                                ++first_difference;
                            auto context_start = first_difference > 40 ? first_difference - 40 : 0;
                            auto expected_context = expected_bytes.substring_view(context_start, min(static_cast<size_t>(80), expected_bytes.length() - context_start));
                            auto actual_context = actual_bytes.substring_view(context_start, min(static_cast<size_t>(80), actual_bytes.length() - context_start));
                            warnln("Nested restore snapshot first difference byte={} expected_context=[{}] actual_context=[{}]", first_difference, expected_context, actual_context);
                        }
                        timeout_timer->stop();
                        fail_fixture("nested restore changed the exact tree or loaded a dormant row after a bounded event-loop settle"sv);
                        return;
                    }
                    timeout_timer->stop();
                    outln("PASS: nested bookmark stack IDs, incarnations, order, and hierarchy restored exactly; dormant leaves stayed unloaded through a bounded settle.");
                    QCoreApplication::exit(0);
                });
                return;
            }

            ordinary_background_tab = window.try_new_tab_from_url(ordinary_background_url, Web::HTML::ActivateTab::No, BrowserWindow::TabLocation::end());
            if (!ordinary_background_tab) {
                fail_fixture("the ordinary background tab request was refused"sv);
                return;
            }
            ordinary_tab_started = true;
            return;
        }

        if (!bulk_import_started) {
            if (!ordinary_background_tab || !ordinary_background_tab->is_loaded() || ordinary_background_tab->view().is_loading()
                || ordinary_background_tab->view().title().to_utf8() != "Ordinary background tab"sv)
                return;
            if (window.current_tab() != original_tab) {
                fail_fixture("ordinary background navigation changed the active tab"sv);
                return;
            }

            auto identity_result = window.session().logical_tab_identity(original_tab->logical_tab_id());
            if (identity_result.is_error() || !identity_result.value().has_value()) {
                fail_fixture("the selected native tab has no persisted logical identity"sv);
                return;
            }
            auto identity = identity_result.value().value();

            auto& model = window.session().tab_model();
            observed_model = &model;
            auto observer_result = model.add_change_observer([&](WebView::TabModelDelta const& delta) {
                bool is_structural = !delta.inserted.is_empty() || !delta.removed.is_empty() || !delta.moved.is_empty();
                if (!is_structural)
                    return;
                ++structural_delta_count;
                inserted_item_count += delta.inserted.size();
                removed_item_count += delta.removed.size();
                moved_item_count += delta.moved.size();
            });
            if (observer_result.is_error()) {
                fail_fixture("could not observe the real session model publication"sv);
                return;
            }
            observer_id = observer_result.release_value();

            if (qEnvironmentVariable("NATIVE_TAB_FIXTURE_MEASURE_UI") == QStringLiteral("1"))
                log_import_memory_marker("pre-import"sv);
            bulk_import_started = true;
            ErrorOr<void> import_result;
            if (nested_seed) {
                for (auto nested_folder : { nested_100_id.value(), nested_1000_id.value(), nested_parent_id.value() }) {
                    import_result = window.open_bookmark_folder_as_stack_from_dashboard(identity, nested_folder, false);
                    if (import_result.is_error())
                        break;
                }
            } else if (bulk_foreground) {
                log_fixture_phase(phase_clock, "dashboard-foreground-import-begin"sv);
                import_result = window.open_bookmark_folder_as_stack_from_dashboard(identity, folder_id.value(), true);
                log_fixture_phase(phase_clock, "dashboard-foreground-import-returned"sv);
            } else {
                auto folder = Application::bookmark_store().find_item_by_id(folder_id.value());
                poll_timer->stop();
                log_fixture_phase(phase_clock, "background-context-dispatch-begin"sv);
                bool dispatched = folder.has_value() && folder->is_folder()
                    && invoke_bookmark_folder_stack_context_action(window, *folder, QStringLiteral("Open Folder as Background Tab Stack"), phase_clock);
                log_fixture_phase(phase_clock, "background-context-dispatch-returned"sv);
                poll_timer->start();
                if (!dispatched) {
                    model.remove_change_observer(observer_id.value());
                    observer_id.clear();
                    fail_fixture("the actual bookmark-folder context menu did not dispatch its background stack action"sv);
                    return;
                }
            }
            if ((nested_seed || bulk_foreground) && import_result.is_error()) {
                model.remove_change_observer(observer_id.value());
                observer_id.clear();
                fail_fixture("the native bookmark-folder stack import failed"sv);
                return;
            }

            log_fixture_phase(phase_clock, "post-import-model-validation-begin"sv);
            size_t loaded_tab_hosts = 0;
            for (int index = 0; index < window.tab_count(); ++index) {
                auto* tab = window.tab_at(index);
                if (tab && tab->is_loaded())
                    ++loaded_tab_hosts;
            }

            auto counts = model.lifecycle_counts();
            auto window_id = window.session_window_id();
            if (!window_id.has_value()) {
                fail_fixture("the browser window has no native session identity"sv);
                return;
            }
            auto active_tab = model.active_tab(window_id.value());
            auto selected_tab = model.selected_tab(window_id.value());

            size_t expected_rows = nested_seed ? 4102u : 3002u;
            size_t expected_stacks = nested_seed ? 5u : 1u;
            size_t expected_structural_deltas = nested_seed ? 3u : 1u;
            size_t expected_inserted = nested_seed ? 4105u : 3001u;
            auto expected_active = original_tab->logical_tab_id();
            if (bulk_foreground) {
                auto stack = model.children(window.session_window_id().value()).last();
                VERIFY(stack.kind == WebView::ModelItemId::Kind::Stack);
                auto first_child = model.children(window.session_window_id().value(), WebView::StackId { stack.value }).first();
                VERIFY(first_child.kind == WebView::ModelItemId::Kind::Tab);
                expected_active = WebView::SessionTabId { first_child.value };
            }
            bool expected_current_window_tab = window.current_tab()
                && window.current_tab()->logical_tab_id() == (bulk_foreground ? expected_active : original_tab->logical_tab_id());
            bool tree_valid = false;
            if (nested_seed) {
                tree_valid = nested_tree_matches(model, window.session_window_id().value(), base_url.bytes_as_string_view());
            } else if (auto imported_stack = root_stack_named(model, window.session_window_id().value(), "Native stack scale fixture"sv); imported_stack.has_value()) {
                tree_valid = leaf_stack_matches(model, window.session_window_id().value(), imported_stack.value(), 3000, base_url.bytes_as_string_view(), "bulk"sv, "Bulk leaf"sv);
            }
            bool valid = static_cast<size_t>(window.tab_count()) == expected_rows
                && model.tab_count() == expected_rows
                && model.stack_count() == expected_stacks
                && counts.dormant_tab_count == (nested_seed ? 4100u : (bulk_foreground ? 2999u : 3000u))
                && loaded_tab_hosts >= 2u && loaded_tab_hosts <= (bulk_foreground ? 3u : 2u)
                && expected_current_window_tab
                && active_tab.has_value() && active_tab.value() == expected_active
                && selected_tab.has_value() && selected_tab.value() == expected_active
                && tree_valid
                && structural_delta_count == expected_structural_deltas
                && inserted_item_count == expected_inserted
                && removed_item_count == 0
                && moved_item_count == 0;
            log_fixture_phase(phase_clock, valid ? "post-import-model-validation-pass"sv : "post-import-model-validation-fail"sv);

            if (!valid) {
                warnln("native-scale state: widgets={} rows={} stacks={} dormant={} loaded_hosts={} structural_deltas={} inserted={} removed={} moved={}",
                    window.tab_count(), model.tab_count(), model.stack_count(), counts.dormant_tab_count,
                    loaded_tab_hosts, structural_delta_count, inserted_item_count, removed_item_count, moved_item_count);
                fail_fixture("ordinary background behavior or selected native scale invariants did not hold"sv);
                return;
            }

            if (nested_seed) {
                auto snapshot = canonical_stack_snapshot(window);
                auto receipt_path = ak_string_from_qstring(qEnvironmentVariable("NATIVE_TAB_FIXTURE_TREE_RECEIPT"));
                if (snapshot.is_error() || receipt_path.is_empty() || save_tree_receipt(receipt_path.bytes_as_string_view(), snapshot.value().bytes_as_string_view()).is_error()) {
                    fail_fixture("unable to persist exact nested tree receipt"sv);
                    return;
                }
            }

            poll_timer->stop();
            QTimer::singleShot(200, &window, [&, nested_seed, bulk_foreground, expected_rows, expected_stacks, expected_structural_deltas, expected_inserted, expected_active] {
                if (qEnvironmentVariable("NATIVE_TAB_FIXTURE_MEASURE_UI") == QStringLiteral("1"))
                    log_import_memory_marker("settled"sv);
                size_t settled_loaded_tab_hosts = 0;
                for (int index = 0; index < window.tab_count(); ++index) {
                    auto* tab = window.tab_at(index);
                    if (tab && tab->is_loaded())
                        ++settled_loaded_tab_hosts;
                }

                auto settled_counts = observed_model->lifecycle_counts();
                auto settled_window_id = window.session_window_id();
                auto settled_active_tab = settled_window_id.has_value() ? observed_model->active_tab(settled_window_id.value()) : Optional<WebView::SessionTabId> {};
                auto settled_selected_tab = settled_window_id.has_value() ? observed_model->selected_tab(settled_window_id.value()) : Optional<WebView::SessionTabId> {};
                auto ordinary_background_loaded = ordinary_background_tab && ordinary_background_tab->is_loaded();
                auto ordinary_background_not_loading = ordinary_background_loaded && !ordinary_background_tab->view().is_loading();
                auto ordinary_background_title_matches = ordinary_background_loaded && ordinary_background_tab->view().title().to_utf8() == "Ordinary background tab"sv;
                auto ordinary_background_id = ordinary_background_tab ? ordinary_background_tab->logical_tab_id() : 0;
                auto settled_current_id = window.current_tab() ? window.current_tab()->logical_tab_id() : 0;
                auto settled_active_id = settled_active_tab.value_or(0);
                auto settled_selected_id = settled_selected_tab.value_or(0);
                auto expected_id = expected_active;
                bool settled_current_matches = window.current_tab()
                    && window.current_tab()->logical_tab_id() == (bulk_foreground ? expected_active : original_tab->logical_tab_id());
                bool settled_active_matches = settled_active_tab.has_value() && settled_active_tab.value() == expected_active;
                bool settled_selection_matches = settled_selected_tab.has_value() && settled_selected_tab.value() == expected_active;
                bool settled_valid = static_cast<size_t>(window.tab_count()) == expected_rows
                    && observed_model->tab_count() == expected_rows
                    && observed_model->stack_count() == expected_stacks
                    && settled_counts.dormant_tab_count == (nested_seed ? 4100u : (bulk_foreground ? 2999u : 3000u))
                    && settled_loaded_tab_hosts >= 2u && settled_loaded_tab_hosts <= (bulk_foreground ? 3u : 2u)
                    && ordinary_background_loaded
                    && ordinary_background_not_loading
                    && ordinary_background_title_matches
                    && settled_current_matches
                    && settled_active_matches
                    && settled_selection_matches
                    && structural_delta_count == expected_structural_deltas
                    && inserted_item_count == expected_inserted
                    && removed_item_count == 0
                    && moved_item_count == 0;

                if (observer_id.has_value()) {
                    observed_model->remove_change_observer(observer_id.value());
                    observer_id.clear();
                }
                timeout_timer->stop();
                if (!settled_valid) {
                    warnln("settled identity detail: ordinary_loaded={} ordinary_not_loading={} ordinary_title_matches={} ordinary_tab_id={} current_tab_id={} current_matches={} expected_active_id={} active_tab_id={} active_matches={} selected_tab_id={} selection_matches={}",
                        ordinary_background_loaded, ordinary_background_not_loading, ordinary_background_title_matches,
                        ordinary_background_id, settled_current_id, settled_current_matches, expected_id,
                        settled_active_id, settled_active_matches, settled_selected_id, settled_selection_matches);
                    warnln("settled native-scale state: widgets={} rows={} stacks={} dormant={} loaded_hosts={} structural_deltas={} inserted={} removed={} moved={}",
                        window.tab_count(), observed_model->tab_count(), observed_model->stack_count(), settled_counts.dormant_tab_count,
                        settled_loaded_tab_hosts, structural_delta_count, inserted_item_count, removed_item_count, moved_item_count);
                    fail_fixture("a queued UI turn changed the ordinary hosts, selection, or dormant stack state"sv);
                    return;
                }

                if (qEnvironmentVariable("NATIVE_TAB_FIXTURE_MEASURE_UI") == QStringLiteral("1")) {
                    auto window_id = window.session_window_id();
                    if (!window_id.has_value() || !measure_visible_native_stack_interactions(window, *observed_model, window_id.value())) {
                        fail_fixture("visible native stack interaction did not produce its exact scroll and no-mutation results"sv);
                        return;
                    }
                }

                if (nested_seed) {
                    outln("PASS: actual child and parent bookmark actions preserved nested 100/1,000/3,000 hierarchy with bounded native host materialization.");
                } else if (bulk_foreground) {
                    outln("PASS: foreground 3,000-row import added at most one live host; ordinary background navigation remained loaded.");
                } else {
                    outln("PASS: ordinary background navigation loaded once; 3,000-row background stack stayed dormant through bounded settle.");
                }
                QCoreApplication::exit(0);
            });
        }
    });
    poll_timer->start();

    return application->execute();
}
