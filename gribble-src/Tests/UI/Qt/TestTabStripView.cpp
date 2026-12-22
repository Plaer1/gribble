/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Array.h>
#include <AK/StdLibExtras.h>
#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <LibWebView/TabModel.h>
#include <UI/Qt/TabStripView.h>

#include <QAccessible>
#include <QAccessibleActionInterface>
#include <QApplication>
#include <QColor>
#include <QCursor>
#include <QImage>
#include <QRect>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMouseEvent>
#include <QScrollBar>
#include <QWheelEvent>

#include <memory>

using namespace WebView;

namespace Ladybird {
class TabStripViewTestAccess {
public:
    static Optional<size_t> index_of(TabStripView const& view, ModelItemId item)
    {
        return view.index_of(item);
    }

    static QRect close_button_rect(TabStripView const& view, size_t index)
    {
        return view.close_button_rect(index);
    }

    static QRect audio_button_rect(TabStripView const& view, size_t index)
    {
        return view.audio_button_rect(index);
    }

    static QRect item_rect(TabStripView const& view, size_t index)
    {
        return view.item_rect(index);
    }

    static bool close_button_visible(TabStripView const& view, ModelItemId item)
    {
        return view.close_button_visible(item);
    }

    static bool dispatch(TabStripView& target, QObject const* source, QMimeData const& mime, QPoint global_position, Optional<ModelItemId> item, bool is_drop)
    {
        return target.dispatch_native_drag_payload(source, mime, global_position, item, is_drop);
    }
};
}

static URL::URL strip_test_url()
{
    auto parsed = URL::Parser::basic_parse("https://example.test/"sv);
    VERIFY(parsed.has_value());
    return parsed.release_value();
}

struct AccessibleUpdateCapture {
    QAccessibleInterface* target_interface { nullptr };
    size_t focus_events_for_target { 0 };
    size_t target_focus_events_with_focused_state { 0 };
    size_t selection_events { 0 };
};

static AccessibleUpdateCapture* s_accessible_update_capture;

static void capture_accessible_update(QAccessibleEvent* event)
{
    if (!s_accessible_update_capture)
        return;
    if (event->type() == QAccessible::Selection)
        ++s_accessible_update_capture->selection_events;
    if (event->type() != QAccessible::Focus || event->accessibleInterface() != s_accessible_update_capture->target_interface)
        return;
    ++s_accessible_update_capture->focus_events_for_target;
    auto* interface = event->accessibleInterface();
    if (interface && interface->state().focused)
        ++s_accessible_update_capture->target_focus_events_with_focused_state;
}

TEST_CASE(stack_colors_render_as_theme_safe_header_accents)
{
    TabModel model;
    MUST(model.create_stack({ .id = { 80 }, .window_id = 1, .name = "outer"_string, .color = "#12AB34"_string }));
    MUST(model.create_stack({ .id = { 81 }, .window_id = 1, .parent_stack = StackId { 80 }, .name = "inner"_string, .color = "blue"_string }));

    Ladybird::TabStripView view(model, 1);
    view.resize(400, 100);
    view.show();
    QApplication::processEvents();
    auto image = QImage(view.viewport()->size(), QImage::Format_ARGB32_Premultiplied);

    view.set_projection(Ladybird::TabStripView::Axis::Horizontal);
    view.set_horizontal_nesting(true);
    QApplication::processEvents();
    view.viewport()->render(&image);
    EXPECT_NE(image.pixelColor(20, 1), QColor("#12AB34"));
    EXPECT_EQ(image.pixelColor(20, image.height() - 5), QColor("#12AB34"));

    auto options = view.presentation_options();
    options.tabs_on_top = true;
    view.set_presentation_options(options);
    QApplication::processEvents();
    view.viewport()->render(&image);
    EXPECT_EQ(image.pixelColor(20, image.height() - 2), QColor("#12AB34"));

    view.set_projection(Ladybird::TabStripView::Axis::Vertical);
    QApplication::processEvents();
    view.viewport()->render(&image);
    EXPECT_EQ(image.pixelColor(4, 16), QColor("#12AB34"));
    EXPECT_EQ(image.pixelColor(4, 48), QColor("blue"));

    MUST(model.rename_stack({ 80 }, "outer"_string, "not-a-color"_string));
    TabModelDelta invalid_color;
    invalid_color.updated.append(ModelItemId::stack({ 80 }));
    view.refresh(invalid_color);
    view.viewport()->render(&image);
    EXPECT_EQ(image.pixelColor(4, 16), view.palette().color(QPalette::Highlight));

    MUST(model.rename_stack({ 80 }, "outer"_string, {}));
    view.refresh(invalid_color);
    view.viewport()->render(&image);
    EXPECT_EQ(image.pixelColor(4, 16), view.palette().color(QPalette::Highlight));
}

TEST_CASE(resize_keeps_selected_tail_item_visible_in_both_axes)
{
    TabModel model;
    Vector<TabModelRecord> records;
    for (SessionTabId id = 1; id <= 42; ++id)
        records.append({ .id = id, .window_id = 1, .url = strip_test_url() });
    MUST(model.insert_tabs(move(records)));

    Ladybird::TabStripView view(model, 1);
    view.set_projection(Ladybird::TabStripView::Axis::Horizontal, {}, false);
    view.resize(1200, 40);
    view.show();
    QApplication::processEvents();
    auto tail = ModelItemId::tab(42);
    view.set_selected(tail);
    auto is_fully_visible = [&] {
        auto rect = view.item_rect_global(tail);
        if (!rect.has_value())
            return false;
        QRect viewport_rect(view.viewport()->mapToGlobal(QPoint {}), view.viewport()->size());
        return viewport_rect.contains(rect.value());
    };
    ASSERT(is_fully_visible());

    view.resize(800, 40);
    QApplication::processEvents();
    EXPECT(is_fully_visible());
    view.resize(1200, 40);
    QApplication::processEvents();
    EXPECT(is_fully_visible());

    view.set_projection(Ladybird::TabStripView::Axis::Vertical, {}, false);
    view.resize(400, 600);
    QApplication::processEvents();
    view.set_selected(tail);
    ASSERT(is_fully_visible());
    view.resize(400, 160);
    QApplication::processEvents();
    EXPECT(is_fully_visible());
    view.resize(400, 600);
    QApplication::processEvents();
    EXPECT(is_fully_visible());
}

TEST_CASE(selected_hidden_leaf_keeps_root_stack_minimum_width)
{
    TabModel model;
    MUST(model.insert_tabs({
        { .id = 1, .window_id = 1, .title = "First"_string, .url = strip_test_url() },
        { .id = 2, .window_id = 1, .title = "Second"_string, .url = strip_test_url() },
    }));
    MUST(model.create_stack_with_tabs({ .id = { 500 }, .window_id = 1, .name = "Pinned group"_string, .collapsed = true }, { 1, 2 }));
    Vector<TabModelRecord> records;
    for (SessionTabId id = 3; id <= 9; ++id)
        records.append({ .id = id, .window_id = 1, .url = strip_test_url() });
    MUST(model.insert_tabs(move(records)));

    Ladybird::TabStripView view(model, 1);
    view.set_horizontal_nesting(false);
    view.resize(360, 40);
    view.show();
    view.set_selected(ModelItemId::tab(1));
    QApplication::processEvents();

    EXPECT_EQ(view.projection_count(), 8u);
    auto root_rect = view.item_rect_global(ModelItemId::stack({ 500 }));
    ASSERT(root_rect.has_value());
    EXPECT(root_rect->width() >= 60);
}

TEST_CASE(renamed_short_stack_uses_compact_width)
{
    TabModel model;
    MUST(model.insert_tabs({
        { .id = 1, .window_id = 1, .title = "First"_string, .url = strip_test_url() },
        { .id = 2, .window_id = 1, .title = "Second"_string, .url = strip_test_url() },
        { .id = 3, .window_id = 1, .title = "Long sibling title"_string, .url = strip_test_url() },
    }));
    MUST(model.create_stack_with_tabs({ .id = { 500 }, .window_id = 1, .name = "A long stack title"_string, .collapsed = true }, { 1, 2 }));
    Ladybird::TabStripView view(model, 1);
    view.resize(640, 42);
    view.show();
    QApplication::processEvents();

    auto stack = ModelItemId::stack({ 500 });
    auto normal_width = view.item_rect_global(stack).value().width();
    TabModelDelta renamed;
    renamed.updated.append(stack);
    MUST(model.rename_stack({ 500 }, "$"_string, {}));
    view.refresh(renamed);
    auto short_width = view.item_rect_global(stack).value().width();
    EXPECT(short_width < normal_width);
    EXPECT(short_width < 72);
    MUST(model.rename_stack({ 500 }, " "_string, {}));
    view.refresh(renamed);
    auto blank_width = view.item_rect_global(stack).value().width();
    EXPECT(blank_width < short_width);
    view.set_selected(stack);
    EXPECT_EQ(view.item_rect_global(stack).value().width(), blank_width);
}

TEST_CASE(inline_thumbnails_survive_unrelated_structural_refresh)
{
    TabModel model;
    Vector<TabModelRecord> records;
    for (i64 id = 1; id <= 200; ++id)
        records.append({ .id = id, .window_id = 1, .title = "Tab"_string, .url = strip_test_url() });
    MUST(model.insert_tabs(move(records)));

    size_t thumbnail_requests = 0;
    Ladybird::TabStripView view(model, 1);
    view.set_projection(Ladybird::TabStripView::Axis::Vertical);
    auto options = view.presentation_options();
    options.show_tab_thumbnails = true;
    view.set_presentation_options(options);
    view.set_thumbnail_provider([&](auto, QSize size) -> Optional<QPixmap> {
        ++thumbnail_requests;
        QPixmap thumbnail(size);
        thumbnail.fill(Qt::blue);
        return thumbnail;
    });
    view.resize(380, 240);
    view.show();
    QApplication::processEvents();
    auto image = QImage(view.viewport()->size(), QImage::Format_ARGB32_Premultiplied);
    view.viewport()->render(&image);
    EXPECT(thumbnail_requests > 0);
    auto requests_before_insert = thumbnail_requests;

    Vector<TabModelRecord> inserted_records;
    inserted_records.append({ .id = 201, .window_id = 1, .title = "New tab"_string, .url = strip_test_url() });
    MUST(model.insert_tabs(move(inserted_records)));
    TabModelDelta inserted;
    inserted.inserted.append(ModelItemId::tab(201));
    view.refresh(inserted);
    view.viewport()->render(&image);
    EXPECT_EQ(thumbnail_requests, requests_before_insert);

    TabModelDelta updated;
    updated.updated.append(ModelItemId::tab(1));
    view.refresh(updated);
    view.viewport()->render(&image);
    EXPECT_EQ(thumbnail_requests, requests_before_insert + 1);
}

TEST_CASE(virtualized_projection_scroll_and_metadata_refresh)
{
    TabModel model;
    MUST(model.create_stack({ .id = { 50 }, .window_id = 1, .name = "large stack"_string, .collapsed = true }));
    Vector<TabModelRecord> records;
    for (i64 id = 1; id <= 3000; ++id)
        records.append({ .id = id, .window_id = 1, .parent_stack = StackId { 50 }, .title = MUST(String::formatted("Tab {}", id)), .url = strip_test_url() });
    MUST(model.insert_tabs(move(records)));

    QWidget host;
    Ladybird::TabStripView view(model, 1, &host);
    view.set_projection(Ladybird::TabStripView::Axis::Vertical);
    host.resize(380, 240);
    view.resize(host.size());
    host.show();
    QApplication::processEvents();

    EXPECT_EQ(view.projection_count(), 3001u);
    auto image = QImage(view.viewport()->size(), QImage::Format_ARGB32_Premultiplied);
    view.viewport()->render(&image);
    EXPECT(view.last_painted_count() <= 12u);
    EXPECT_EQ(view.projection_rebuild_count(), 2u);
    EXPECT(host.findChildren<QWidget*>().size() < 10);

    MUST(model.set_collapsed({ 50 }, false));
    TabModelDelta expanded;
    expanded.updated.append(ModelItemId::stack({ 50 }));
    view.refresh(expanded);
    EXPECT_EQ(view.projection_count(), 3001u);
    auto rebuilds = view.projection_rebuild_count();

    view.verticalScrollBar()->setValue(view.verticalScrollBar()->maximum());
    QApplication::processEvents();
    view.viewport()->render(&image);
    EXPECT(view.last_painted_count() <= 12u);
    EXPECT_EQ(view.projection_rebuild_count(), rebuilds);
    auto bottom = view.item_at(QPoint(8, view.viewport()->height() - 8));
    EXPECT(bottom.has_value());
    EXPECT_EQ(bottom->value, 3000);
    view.set_selected(ModelItemId::tab(3000));

    view.verticalScrollBar()->setValue(31);
    auto partial_row_range = view.visible_range();
    auto expected_partial_rows = (static_cast<size_t>(31) + static_cast<size_t>(view.viewport()->height()) + 31) / 32;
    EXPECT_EQ(partial_row_range.end - partial_row_range.first, expected_partial_rows);
    auto partial_row_hit = view.item_at(QPoint(8, view.viewport()->height() - 8));
    EXPECT(partial_row_hit.has_value());
    auto expected_partial_index = static_cast<i64>((31 + view.viewport()->height() - 8) / 32);
    EXPECT_EQ(partial_row_hit->value, expected_partial_index);

    MUST(model.set_tab_metadata(3000, "Renamed"_string, strip_test_url()));
    TabModelDelta metadata;
    metadata.updated.append(ModelItemId::tab(3000));
    view.refresh(metadata);
    EXPECT_EQ(view.projection_rebuild_count(), rebuilds);

    MUST(model.set_collapsed({ 50 }, true));
    TabModelDelta collapsed;
    collapsed.updated.append(ModelItemId::stack({ 50 }));
    view.refresh(collapsed);
    EXPECT_EQ(view.projection_count(), 3001u);
    EXPECT_EQ(view.projection_rebuild_count(), rebuilds);
    EXPECT(view.selected().has_value() && *view.selected() == ModelItemId::tab(3000));
}

TEST_CASE(root_stack_legacy_collapsed_bit_does_not_hide_browsed_descendants_and_horizontal_wheel)
{
    TabModel model;
    MUST(model.create_stack({ .id = { 90 }, .window_id = 1, .name = "root"_string, .collapsed = true }));
    MUST(model.create_stack({ .id = { 91 }, .window_id = 1, .parent_stack = StackId { 90 }, .name = "nested"_string }));
    Vector<TabModelRecord> records;
    for (i64 id = 1; id <= 20; ++id)
        records.append({ .id = id, .window_id = 1, .parent_stack = StackId { 91 }, .url = strip_test_url() });
    for (i64 id = 101; id <= 120; ++id)
        records.append({ .id = id, .window_id = 1, .url = strip_test_url() });
    MUST(model.insert_tabs(move(records)));

    QWidget host;
    Ladybird::TabStripView view(model, 1, &host);
    view.set_projection(Ladybird::TabStripView::Axis::Vertical, StackId { 90 });
    host.resize(360, 200);
    view.resize(host.size());
    host.show();
    QApplication::processEvents();
    EXPECT_EQ(view.projection_count(), 21u);

    MUST(model.set_collapsed({ 90 }, false));
    TabModelDelta root_expanded;
    root_expanded.updated.append(ModelItemId::stack({ 90 }));
    view.refresh(root_expanded);
    EXPECT_EQ(view.projection_count(), 21u);

    view.set_projection(Ladybird::TabStripView::Axis::Horizontal, {}, false);
    EXPECT_EQ(view.projection_count(), 21u);
    auto presentation_options = view.presentation_options();
    presentation_options.overflow_mode = Ladybird::TabStripView::OverflowMode::FixedWidthScroll;
    view.set_presentation_options(presentation_options);
    auto image = QImage(view.viewport()->size(), QImage::Format_ARGB32_Premultiplied);
    view.viewport()->render(&image);
    EXPECT(view.last_painted_count() <= 4u);
    auto rebuilds = view.projection_rebuild_count();
    QWheelEvent wheel(QPointF(40, 20), QPointF(40, 20), QPoint(), QPoint(0, -240), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
    QApplication::sendEvent(view.viewport(), &wheel);
    EXPECT(view.horizontalScrollBar()->value() > 0);
    EXPECT_EQ(view.projection_rebuild_count(), rebuilds);
}

TEST_CASE(accessible_projection_has_stable_lazy_children_and_safe_invalidation)
{
    TabModel model;
    MUST(model.create_stack({ .id = { 150 }, .window_id = 1, .name = "accessible group"_string }));
    Vector<TabModelRecord> records;
    for (i64 id = 1; id <= 3000; ++id)
        records.append({ .id = id, .window_id = 1, .parent_stack = StackId { 150 }, .title = "Accessible tab"_string, .url = strip_test_url() });
    MUST(model.insert_tabs(move(records)));

    auto view = std::make_unique<Ladybird::TabStripView>(model, 1);
    view->set_projection(Ladybird::TabStripView::Axis::Vertical);
    view->resize(360, 240);
    view->show();
    QApplication::processEvents();
    auto* accessible = QAccessible::queryAccessibleInterface(view.get());
    ASSERT(accessible);
    EXPECT_EQ(accessible->role(), QAccessible::Tree);
    EXPECT_EQ(accessible->childCount(), 1);

    auto* stack_accessible = accessible->child(0);
    ASSERT(stack_accessible);
    EXPECT_EQ(stack_accessible->childCount(), 3000);
    auto* first_tab_accessible = stack_accessible->child(0);
    auto* last_tab_accessible = stack_accessible->child(2999);
    ASSERT(first_tab_accessible);
    ASSERT(last_tab_accessible);
    EXPECT_EQ(stack_accessible->role(), QAccessible::TreeItem);
    EXPECT_EQ(first_tab_accessible->text(QAccessible::Name), QStringLiteral("Accessible tab"));
    EXPECT_EQ(first_tab_accessible->parent(), stack_accessible);
    EXPECT_EQ(stack_accessible->indexOfChild(first_tab_accessible), 0);
    EXPECT(last_tab_accessible->state().offscreen);
    EXPECT_EQ(accessible->childAt(view->viewport()->mapToGlobal(QPoint(10, 10)).x(), view->viewport()->mapToGlobal(QPoint(10, 10)).y()), stack_accessible);

    Vector<ModelItemId> activated;
    view->set_on_activate([&](auto id) { activated.append(id); });
    auto* tab_actions = first_tab_accessible->actionInterface();
    ASSERT(tab_actions);
    tab_actions->doAction(QAccessibleActionInterface::pressAction());
    EXPECT(activated.size() == 1 && activated[0] == ModelItemId::tab(1));
    tab_actions->doAction(QAccessibleActionInterface::setFocusAction());

    auto* stack_actions = stack_accessible->actionInterface();
    ASSERT(stack_actions);
    EXPECT(!stack_actions->actionNames().contains(QAccessibleActionInterface::toggleAction()));

    view->set_selected(ModelItemId::tab(1));
    view->setFocus(Qt::OtherFocusReason);
    QApplication::processEvents();
    EXPECT(first_tab_accessible->state().selected);
    EXPECT(first_tab_accessible->state().focused);

    auto first_id = QAccessible::uniqueId(first_tab_accessible);
    MUST(model.set_tab_metadata(1, "Renamed accessible tab"_string, strip_test_url()));
    TabModelDelta metadata;
    metadata.updated.append(ModelItemId::tab(1));
    view->refresh(metadata);
    auto* after_metadata = stack_accessible->child(0);
    EXPECT_EQ(after_metadata, first_tab_accessible);
    EXPECT_EQ(after_metadata->text(QAccessible::Name), QStringLiteral("Renamed accessible tab"));

    MUST(model.reorder(ModelItemId::tab(1), 10));
    TabModelDelta reordered;
    reordered.moved.append(ModelItemId::tab(1));
    view->refresh(reordered);
    EXPECT_EQ(stack_accessible->child(10), first_tab_accessible);

    MUST(model.set_collapsed({ 150 }, true));
    TabModelDelta collapsed;
    collapsed.updated.append(ModelItemId::stack({ 150 }));
    view->refresh(collapsed);
    EXPECT_EQ(accessible->childCount(), 1);
    EXPECT_EQ(stack_accessible->childCount(), 3000);
    EXPECT(stack_accessible->state().expanded);
    EXPECT(QAccessible::accessibleInterface(first_id));

    auto* recreated_tab = stack_accessible->child(10);
    ASSERT(recreated_tab);
    auto removed_id = QAccessible::uniqueId(recreated_tab);
    auto closed = MUST(model.close_snapshot({ 1 }));
    EXPECT_EQ(closed.size(), 1u);
    TabModelDelta removed;
    removed.removed.append(ModelItemId::tab(1));
    view->refresh(removed);
    EXPECT(!QAccessible::accessibleInterface(removed_id));

    auto* tab_interface = stack_accessible->child(0);
    ASSERT(tab_interface);
    auto destruction_id = QAccessible::uniqueId(tab_interface);
    accessible = nullptr;
    view.reset();
    EXPECT(!QAccessible::accessibleInterface(destruction_id));
}

TEST_CASE(horizontal_accessibility_uses_tab_roles)
{
    TabModel model;
    MUST(model.insert_tabs({ { .id = 44, .window_id = 1, .title = "Horizontal tab"_string, .url = strip_test_url() } }));
    Ladybird::TabStripView view(model, 1);
    auto* accessible = QAccessible::queryAccessibleInterface(&view);
    ASSERT(accessible);
    EXPECT_EQ(accessible->role(), QAccessible::PageTabList);
    ASSERT(accessible->childCount() == 1);
    auto* tab = accessible->child(0);
    ASSERT(tab);
    EXPECT_EQ(tab->role(), QAccessible::PageTab);
    EXPECT_EQ(tab->text(QAccessible::Name), QStringLiteral("Horizontal tab"));
}


TEST_CASE(hidden_or_modified_close_glyph_hit_regions_remain_tab_selection)
{
    TabModel model;
    MUST(model.insert_tabs({
        { .id = 1, .window_id = 1, .title = "Selected"_string, .url = strip_test_url(), .lifecycle = TabLifecycle::Live },
        { .id = 2, .window_id = 1, .title = "Target"_string, .url = strip_test_url(), .lifecycle = TabLifecycle::Live },
    }));

    Ladybird::TabStripView view(model, 1);
    view.resize(480, 40);
    view.show();
    view.set_projection(Ladybird::TabStripView::Axis::Horizontal, {}, false);
    view.set_selected(ModelItemId::tab(1));
    size_t closes = 0;
    view.set_on_close_requested([&](auto) { ++closes; });
    QApplication::processEvents();

    auto target = view.item_rect_global(ModelItemId::tab(2));
    ASSERT(target.has_value());
    auto hidden_close_point = QPoint(target->right() - 17, target->center().y());
    auto local = view.viewport()->mapFromGlobal(hidden_close_point);
    auto global = view.viewport()->mapToGlobal(local);
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(local), QPointF(local), QPointF(global), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(view.viewport(), &press);
    QMouseEvent release(QEvent::MouseButtonRelease, QPointF(local), QPointF(local), QPointF(global), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(view.viewport(), &release);
    EXPECT_EQ(closes, 0u);
    EXPECT(view.selected() == Optional<ModelItemId> { ModelItemId::tab(2) });

    auto selected = view.item_rect_global(ModelItemId::tab(2));
    ASSERT(selected.has_value());
    auto modified_close_point = QPoint(selected->right() - 17, selected->center().y());
    local = view.viewport()->mapFromGlobal(modified_close_point);
    global = view.viewport()->mapToGlobal(local);
    QMouseEvent modified_press(QEvent::MouseButtonPress, QPointF(local), QPointF(local), QPointF(global), Qt::LeftButton, Qt::LeftButton, Qt::ControlModifier);
    QApplication::sendEvent(view.viewport(), &modified_press);
    QMouseEvent modified_release(QEvent::MouseButtonRelease, QPointF(local), QPointF(local), QPointF(global), Qt::LeftButton, Qt::NoButton, Qt::ControlModifier);
    QApplication::sendEvent(view.viewport(), &modified_release);
    EXPECT_EQ(closes, 0u);
    EXPECT(view.selected_tab_ids().contains_slow(SessionTabId { 2 }));
}

TEST_CASE(projected_audio_control_toggles_without_selecting_or_activating_leaf)
{
    TabModel model;
    MUST(model.insert_tabs({
        { .id = 1, .window_id = 1, .title = "Selected"_string, .url = strip_test_url(), .lifecycle = TabLifecycle::Live },
        { .id = 2, .window_id = 1, .title = "Playing"_string, .url = strip_test_url(), .lifecycle = TabLifecycle::Live },
    }));

    Ladybird::TabStripView view(model, 1);
    view.resize(480, 40);
    view.show();
    view.set_projection(Ladybird::TabStripView::Axis::Horizontal, {}, false);
    view.set_selected(ModelItemId::tab(1));
    QPixmap icon_pixmap(16, 16);
    icon_pixmap.fill(Qt::darkGreen);
    view.set_audio_provider([&](SessionTabId id) -> Optional<Ladybird::TabStripView::AudioState> {
        if (id != 2)
            return {};
        return Ladybird::TabStripView::AudioState { .icon = QIcon(icon_pixmap), .tooltip = QStringLiteral("Muted by audio policy"), .accessible_state = QStringLiteral("Muted") };
    });
    SessionTabId toggled_id = 0;
    size_t activations = 0;
    view.set_on_audio_toggle([&](SessionTabId id) { toggled_id = id; });
    view.set_on_activate([&](ModelItemId) { ++activations; });
    QApplication::processEvents();

    auto index = Ladybird::TabStripViewTestAccess::index_of(view, ModelItemId::tab(2));
    ASSERT(index.has_value());
    auto local = Ladybird::TabStripViewTestAccess::audio_button_rect(view, index.value()).center();
    auto global = view.viewport()->mapToGlobal(local);
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(local), QPointF(local), QPointF(global), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(view.viewport(), &press);
    QMouseEvent release(QEvent::MouseButtonRelease, QPointF(local), QPointF(local), QPointF(global), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(view.viewport(), &release);

    EXPECT_EQ(toggled_id, 2u);
    EXPECT_EQ(activations, 0u);
    EXPECT(view.selected() == Optional<ModelItemId> { ModelItemId::tab(1) });

    // Fixed-width scrolling can make a leaf narrower than its speaker and close controls.
    // The mute target stays inside the row; when the configured close target would overlap,
    // the close glyph/hit target yields to mute instead of swapping targets under the pointer.
    auto options = Ladybird::TabStripView::PresentationOptions {};
    options.overflow_mode = Ladybird::TabStripView::OverflowMode::FixedWidthScroll;
    options.preferred_horizontal_item_width = 36;
    options.close_button_policy = Ladybird::TabStripView::CloseButtonPolicy::Always;
    options.close_button_side = Ladybird::TabStripView::CloseButtonSide::Left;
    view.set_presentation_options(options);
    index = Ladybird::TabStripViewTestAccess::index_of(view, ModelItemId::tab(2));
    ASSERT(index.has_value());
    auto audio_rect = Ladybird::TabStripViewTestAccess::audio_button_rect(view, index.value());
    auto row_rect = Ladybird::TabStripViewTestAccess::item_rect(view, index.value());
    EXPECT(row_rect.contains(audio_rect));
    if (audio_rect.intersects(Ladybird::TabStripViewTestAccess::close_button_rect(view, index.value())))
        EXPECT(!Ladybird::TabStripViewTestAccess::close_button_visible(view, ModelItemId::tab(2)));
    options.close_button_side = Ladybird::TabStripView::CloseButtonSide::Right;
    view.set_presentation_options(options);
    index = Ladybird::TabStripViewTestAccess::index_of(view, ModelItemId::tab(2));
    ASSERT(index.has_value());
    audio_rect = Ladybird::TabStripViewTestAccess::audio_button_rect(view, index.value());
    row_rect = Ladybird::TabStripViewTestAccess::item_rect(view, index.value());
    EXPECT(row_rect.contains(audio_rect));
    if (audio_rect.intersects(Ladybird::TabStripViewTestAccess::close_button_rect(view, index.value())))
        EXPECT(!Ladybird::TabStripViewTestAccess::close_button_visible(view, ModelItemId::tab(2)));

    view.resize(240, 120);
    view.set_projection(Ladybird::TabStripView::Axis::Vertical, {}, false);
    QApplication::processEvents();
    index = Ladybird::TabStripViewTestAccess::index_of(view, ModelItemId::tab(2));
    ASSERT(index.has_value());
    local = Ladybird::TabStripViewTestAccess::audio_button_rect(view, index.value()).center();
    global = view.viewport()->mapToGlobal(local);
    QMouseEvent vertical_press(QEvent::MouseButtonPress, QPointF(local), QPointF(local), QPointF(global), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(view.viewport(), &vertical_press);
    QMouseEvent vertical_release(QEvent::MouseButtonRelease, QPointF(local), QPointF(local), QPointF(global), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(view.viewport(), &vertical_release);
    EXPECT_EQ(toggled_id, 2u);
    EXPECT_EQ(activations, 0u);
    EXPECT(view.selected() == Optional<ModelItemId> { ModelItemId::tab(1) });

    auto* accessible_root = QAccessible::queryAccessibleInterface(&view);
    ASSERT(accessible_root && accessible_root->childCount() == 2);
    auto* playing_tab = accessible_root->child(1);
    ASSERT(playing_tab);
    EXPECT(playing_tab->text(QAccessible::Name).contains(QStringLiteral("Muted")));
    auto* actions = playing_tab->interface_cast(QAccessible::ActionInterface);
    ASSERT(actions);
    EXPECT(static_cast<QAccessibleActionInterface*>(actions)->actionNames().contains(QStringLiteral("Toggle tab audio")));
}

TEST_CASE(preferred_horizontal_extent_does_not_feedback_from_the_viewport)
{
    TabModel model;
    MUST(model.insert_tabs({
        { .id = 1, .window_id = 1, .title = "One"_string, .url = strip_test_url(), .lifecycle = TabLifecycle::Live },
        { .id = 2, .window_id = 1, .title = "Two"_string, .url = strip_test_url(), .lifecycle = TabLifecycle::Live },
        { .id = 3, .window_id = 1, .title = "Three"_string, .url = strip_test_url(), .lifecycle = TabLifecycle::Live },
    }));

    Ladybird::TabStripView view(model, 1);
    view.set_projection(Ladybird::TabStripView::Axis::Horizontal, {}, false);
    view.resize(240, 36);
    view.show();
    QApplication::processEvents();
    auto preferred_extent = view.preferred_projection_content_extent();
    EXPECT(preferred_extent > view.projection_content_extent());

    view.resize(1200, 36);
    QApplication::processEvents();
    EXPECT_EQ(view.preferred_projection_content_extent(), preferred_extent);
}

TEST_CASE(horizontal_width_limit_and_alignment_share_paint_and_hit_geometry)
{
    using Ladybird::TabStripView;
    TabModel model;
    MUST(model.insert_tabs({
        { .id = 1, .window_id = 1, .title = "One"_string, .url = strip_test_url(), .lifecycle = TabLifecycle::Live },
        { .id = 2, .window_id = 1, .title = "Two"_string, .url = strip_test_url(), .lifecycle = TabLifecycle::Live },
    }));

    TabStripView view(model, 1);
    view.set_projection(TabStripView::Axis::Horizontal, {}, false);
    view.resize(800, 36);
    view.show();
    auto first = ModelItemId::tab(1);
    view.set_selected(first);
    QApplication::processEvents();

    TabStripView::PresentationOptions options;
    options.active_tab_minimum_width = 300;
    options.maximum_horizontal_item_width = 120;
    auto available = view.viewport()->width();
    for (auto alignment : { HorizontalTabAlignment::Left, HorizontalTabAlignment::Center, HorizontalTabAlignment::Right }) {
        options.horizontal_alignment = alignment;
        view.set_presentation_options(options);
        auto first_rect = view.item_rect_global(first);
        ASSERT(first_rect.has_value());
        auto slack = available - 240;
        auto offset = alignment == HorizontalTabAlignment::Left ? 0 : alignment == HorizontalTabAlignment::Center ? slack / 2 : slack;

        EXPECT_EQ(first_rect->width(), 120);
        EXPECT_EQ(view.viewport()->mapFromGlobal(first_rect->topLeft()).x(), offset);
        EXPECT_EQ(view.visible_horizontal_content_end(), offset + 240);
        EXPECT_EQ(view.horizontalScrollBar()->maximum(), 0);
        EXPECT(view.item_at_global(first_rect->center()) == Optional<ModelItemId> { first });
        if (offset > 0)
            EXPECT(!view.item_at_global(QPoint(first_rect->left() - 1, first_rect->center().y())).has_value());
    }

    options.active_tab_minimum_width = 60;
    options.maximum_horizontal_item_width.clear();
    options.expand_horizontal_items = true;
    view.set_presentation_options(options);
    auto expanded_rect = view.item_rect_global(first);
    ASSERT(expanded_rect.has_value());
    EXPECT_EQ(expanded_rect->width(), available / 2);
    EXPECT_EQ(view.visible_horizontal_content_end(), available);

    options.maximum_horizontal_item_width = 120;
    options.expand_horizontal_items = false;
    options.overflow_mode = TabStripView::OverflowMode::FixedWidthScroll;
    view.set_presentation_options(options);
    view.resize(200, 36);
    QApplication::processEvents();
    EXPECT(view.horizontalScrollBar()->maximum() > 0);
    auto overflow_rect = view.item_rect_global(first);
    ASSERT(overflow_rect.has_value());
    EXPECT_EQ(view.viewport()->mapFromGlobal(overflow_rect->topLeft()).x(), 0);
}

TEST_CASE(narrow_horizontal_tabs_and_stacks_keep_titles_until_space_runs_out)
{
    using Ladybird::TabStripView;
    auto render_strip = [](String const& name, int width, TabStripView::Axis axis, Optional<StackId> root, int pixel_ratio, bool hover_close = false) {
        TabModel model;
        if (root.has_value())
            MUST(model.create_stack({ .id = *root, .window_id = 1, .name = "Parent"_string }));
        MUST(model.insert_tabs({
            { .id = 1, .window_id = 1, .parent_stack = root, .title = name, .url = strip_test_url() },
            { .id = 2, .window_id = 1, .parent_stack = root, .title = "Child"_string, .url = strip_test_url() },
            { .id = 3, .window_id = 1, .parent_stack = root, .title = "Sibling"_string, .url = strip_test_url() },
        }));
        MUST(model.create_stack_with_tabs({ .id = { 500 }, .window_id = 1, .parent_stack = root, .name = name, .collapsed = true }, { 2, 3 }));

        TabStripView view(model, 1);
        auto font = view.font();
        font.setPixelSize(16);
        view.setFont(font);
        view.set_projection(axis, root, false);
        auto options = view.presentation_options();
        options.show_close_button = hover_close;
        options.close_button_policy = TabStripView::CloseButtonPolicy::SelectedOrHover;
        options.compact_tab_titles = false;
        options.preferred_horizontal_item_width = width;
        options.overflow_mode = TabStripView::OverflowMode::FixedWidthScroll;
        view.set_presentation_options(options);
        view.resize(axis == TabStripView::Axis::Horizontal ? width * 2 : width, 112);
        view.show();
        QApplication::processEvents();

        QImage image(view.viewport()->size() * pixel_ratio, QImage::Format_ARGB32_Premultiplied);
        image.setDevicePixelRatio(pixel_ratio);
        image.fill(Qt::transparent);
        view.viewport()->render(&image);

        auto crop = [&](ModelItemId item) {
            auto rect = view.item_rect_global(item).value();
            return image.copy(QRect(view.viewport()->mapFromGlobal(rect.topLeft()) * pixel_ratio, rect.size() * pixel_ratio));
        };
        if (hover_close) {
            using Ladybird::TabStripViewTestAccess;
            auto tab = ModelItemId::tab(1);
            auto original_rect = view.item_rect_global(tab).value();
            auto index = TabStripViewTestAccess::index_of(view, tab).value();
            auto close_rect = TabStripViewTestAccess::close_button_rect(view, index);
            auto title_rect = TabStripViewTestAccess::item_rect(view, index);
            title_rect.setRight(close_rect.left() - 4);
            title_rect = title_rect.adjusted(30, 6, 0, -7);
            auto region = QRect(title_rect.topLeft() * pixel_ratio, title_rect.size() * pixel_ratio);
            auto before_hover = image.copy(region);
            auto point = close_rect.center();
            auto global = view.viewport()->mapToGlobal(point);
            QMouseEvent move(QEvent::MouseMove, QPointF(point), QPointF(point), QPointF(global), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(view.viewport(), &move);
            QApplication::processEvents();
            EXPECT(TabStripViewTestAccess::close_button_visible(view, tab));
            EXPECT_EQ(original_rect, view.item_rect_global(tab).value());
            view.viewport()->render(&image);
            // Hover can recolor the card. Compare the title pixels against each image's own fill.
            auto foreground_pixels = [](QImage const& title) {
                auto fill = title.pixelColor(0, 0);
                size_t count = 0;
                for (int y = 0; y < title.height(); ++y) {
                    for (int x = 0; x < title.width(); ++x)
                        count += title.pixelColor(x, y) != fill;
                }
                return count;
            };
            auto after_hover = image.copy(region);
            EXPECT(foreground_pixels(before_hover) > 0);
            EXPECT(foreground_pixels(after_hover) > 0);
        }
        return AK::Array { crop(ModelItemId::tab(1)), crop(ModelItemId::stack({ 500 })) };
    };

    auto const first = "AAAAAAAAAAAA"_string;
    auto const second = "IIIIIIIIIIII"_string;
    for (auto pixel_ratio : { 1, 2 }) {
        for (auto root : { Optional<StackId> {}, Optional<StackId> { StackId { 501 } } }) {
            auto narrow_first = render_strip(first, 63, TabStripView::Axis::Horizontal, root, pixel_ratio);
            auto narrow_second = render_strip(second, 63, TabStripView::Axis::Horizontal, root, pixel_ratio);
            auto wider_first = render_strip(first, 64, TabStripView::Axis::Horizontal, root, pixel_ratio);
            auto wider_second = render_strip(second, 64, TabStripView::Axis::Horizontal, root, pixel_ratio);
            auto vertical_first = render_strip(first, 80, TabStripView::Axis::Vertical, root, pixel_ratio);
            auto vertical_second = render_strip(second, 80, TabStripView::Axis::Vertical, root, pixel_ratio);
            for (size_t index = 0; index < narrow_first.size(); ++index) {
                EXPECT(narrow_first[index] == narrow_second[index]);
                EXPECT(wider_first[index] != wider_second[index]);
                EXPECT(vertical_first[index] != vertical_second[index]);
            }
            render_strip(first, 98, TabStripView::Axis::Horizontal, root, pixel_ratio, true);
        }
    }
}

TEST_CASE(active_title_expands_past_the_cap_and_tracks_title_changes)
{
    using Ladybird::TabStripView;
    TabModel model;
    MUST(model.insert_tabs({
        { .id = 1, .window_id = 1, .title = "One"_string, .url = strip_test_url(), .lifecycle = TabLifecycle::Live },
        { .id = 2, .window_id = 1, .title = "Two"_string, .url = strip_test_url(), .lifecycle = TabLifecycle::Live },
    }));
    TabStripView view(model, 1);
    view.resize(700, 36);
    view.set_presentation_options({ .maximum_horizontal_item_width = 120 });
    view.show();
    auto first = ModelItemId::tab(1);
    auto second = ModelItemId::tab(2);
    view.set_selected(first);
    QApplication::processEvents();

    MUST(model.set_tab_metadata(1, "An active tab with a wider title"_string, strip_test_url()));
    TabModelDelta title_change;
    title_change.updated.append(first);
    view.refresh(title_change);

    auto first_rect = view.item_rect_global(first);
    auto second_rect = view.item_rect_global(second);
    ASSERT(first_rect.has_value() && second_rect.has_value());
    auto label_width = view.fontMetrics().horizontalAdvance(QStringLiteral("An active tab with a wider title"));
    EXPECT(first_rect->width() >= label_width + 65);
    EXPECT_EQ(second_rect->width(), 120);
    EXPECT_EQ(second_rect->left(), first_rect->right() + 1);
    EXPECT(view.item_at_global(first_rect->center()) == Optional<ModelItemId> { first });

    MUST(model.set_tab_metadata(1, "A site can append its brand, page number, promotional message, and a very long subtitle to the document title"_string, strip_test_url()));
    view.refresh(title_change);
    first_rect = view.item_rect_global(first);
    second_rect = view.item_rect_global(second);
    ASSERT(first_rect.has_value() && second_rect.has_value());
    EXPECT_EQ(first_rect->width(), 300);
    EXPECT_EQ(second_rect->left(), first_rect->right() + 1);

    view.resize(210, 36);
    QApplication::processEvents();
    first_rect = view.item_rect_global(first);
    ASSERT(first_rect.has_value());
    EXPECT_EQ(first_rect->width(), view.viewport()->width());
    EXPECT(view.horizontalScrollBar()->maximum() > 0);

    view.set_selected(second);
    first_rect = view.item_rect_global(first);
    ASSERT(first_rect.has_value());
    EXPECT(first_rect->width() <= 120);
}

TEST_CASE(close_alignment_keeps_next_close_target_under_pointer_without_overflow)
{
    TabModel model;
    MUST(model.insert_tabs({
        { .id = 1, .window_id = 1, .title = "One"_string, .url = strip_test_url() },
        { .id = 2, .window_id = 1, .title = "Two"_string, .url = strip_test_url() },
        { .id = 3, .window_id = 1, .title = "Three"_string, .url = strip_test_url() },
    }));
    Ladybird::TabStripView view(model, 1);
    view.resize(400, 36);
    view.show();
    view.set_selected(ModelItemId::tab(1));
    Optional<ModelItemId> close_request;
    view.set_on_close_requested([&](auto item) { close_request = item; });
    QApplication::processEvents();
    EXPECT_EQ(view.horizontalScrollBar()->maximum(), 0);

    auto first_rect = view.item_rect_global(ModelItemId::tab(1));
    ASSERT(first_rect.has_value());
    auto original_width = first_rect->width();
    auto pointer_global = QPoint(first_rect->right() - 17, first_rect->center().y());
    auto original_cursor_position = QCursor::pos();
    QCursor::setPos(pointer_global);
    auto pointer_local = view.viewport()->mapFromGlobal(pointer_global);
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(pointer_local), QPointF(pointer_local), QPointF(pointer_global), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(view.viewport(), &press);
    QMouseEvent release(QEvent::MouseButtonRelease, QPointF(pointer_local), QPointF(pointer_local), QPointF(pointer_global), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(view.viewport(), &release);
    EXPECT(close_request.has_value() && close_request.value() == ModelItemId::tab(1));

    MUST(model.close_snapshot({ 1 }));
    TabModelDelta removed;
    removed.removed.append(ModelItemId::tab(1));
    view.refresh(removed);
    QApplication::processEvents();

    auto next_rect = view.item_rect_global(ModelItemId::tab(2));
    ASSERT(next_rect.has_value());
    EXPECT_EQ(view.horizontalScrollBar()->maximum(), 0);
    EXPECT_EQ(next_rect->width(), original_width);
    EXPECT(view.item_at_global(pointer_global).has_value() && view.item_at_global(pointer_global).value() == ModelItemId::tab(2));
    EXPECT(pointer_global.x() >= next_rect->right() - 26 && pointer_global.x() <= next_rect->right() - 9);
    EXPECT_EQ(next_rect->left(), view.viewport()->mapToGlobal(QPoint(0, 0)).x());
    QCursor::setPos(original_cursor_position);
}

TEST_CASE(close_alignment_freezes_selected_successor_width_once)
{
    TabModel model;
    MUST(model.insert_tabs({
        { .id = 1, .window_id = 1, .title = "One"_string, .url = strip_test_url() },
        { .id = 2, .window_id = 1, .title = "Two"_string, .url = strip_test_url() },
        { .id = 3, .window_id = 1, .title = "Three"_string, .url = strip_test_url() },
    }));
    Ladybird::TabStripView view(model, 1);
    auto options = view.presentation_options();
    options.active_tab_minimum_width = 400;
    view.set_presentation_options(options);
    view.resize(1200, 36);
    view.show();
    view.set_selected(ModelItemId::tab(2));
    Optional<ModelItemId> close_request;
    view.set_on_close_requested([&](auto item) { close_request = item; });
    QApplication::processEvents();

    auto first_rect = view.item_rect_global(ModelItemId::tab(1));
    ASSERT(first_rect.has_value());
    auto original_cursor_position = QCursor::pos();
    QCursor::setPos(first_rect->center());
    QApplication::processEvents();
    first_rect = view.item_rect_global(ModelItemId::tab(1));
    ASSERT(first_rect.has_value());
    auto original_width = first_rect->width();
    auto pointer_global = QPoint(first_rect->right() - 17, first_rect->center().y());
    QCursor::setPos(pointer_global);
    QApplication::processEvents();
    auto pointer_local = view.viewport()->mapFromGlobal(pointer_global);
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(pointer_local), QPointF(pointer_local), QPointF(pointer_global), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(view.viewport(), &press);
    QMouseEvent release(QEvent::MouseButtonRelease, QPointF(pointer_local), QPointF(pointer_local), QPointF(pointer_global), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(view.viewport(), &release);
    EXPECT(close_request.has_value() && close_request.value() == ModelItemId::tab(1));

    MUST(model.close_snapshot({ 1 }));
    TabModelDelta removed;
    removed.removed.append(ModelItemId::tab(1));
    view.refresh(removed);
    QApplication::processEvents();

    auto next_rect = view.item_rect_global(ModelItemId::tab(2));
    auto following_rect = view.item_rect_global(ModelItemId::tab(3));
    ASSERT(next_rect.has_value() && following_rect.has_value());
    EXPECT_EQ(next_rect->left(), view.viewport()->mapToGlobal(QPoint(0, 0)).x());
    EXPECT_EQ(next_rect->width(), original_width);
    EXPECT_EQ(following_rect->left(), next_rect->left() + next_rect->width());
    EXPECT_EQ(view.projection_content_extent(), static_cast<size_t>(next_rect->width() + following_rect->width()));
    EXPECT_EQ(view.horizontalScrollBar()->maximum(), 0);
    EXPECT(view.item_at_global(pointer_global).has_value() && view.item_at_global(pointer_global).value() == ModelItemId::tab(2));
    QCursor::setPos(original_cursor_position);
}

TEST_CASE(tab_strip_geometry_scales_across_root_and_child_projections)
{
    using Ladybird::TabStripView;
    auto verify_projection = [](TabModel const& model, Optional<StackId> root, TabStripView::Axis axis, size_t count, bool exercise_close) {
        TabStripView view(model, 1);
        view.set_projection(axis, root, false);
        view.set_presentation_options({ .reserve_close_space = true, .align_next_close_button = false });
        if (axis == TabStripView::Axis::Horizontal)
            view.resize(900, 36);
        else
            view.resize(300, 520);
        view.show();
        auto selected_id = static_cast<SessionTabId>(count);
        view.set_selected(ModelItemId::tab(selected_id));
        view.ensure_visible(ModelItemId::tab(selected_id));
        QApplication::processEvents();

        bool valid = view.projection_count() == count;
        auto visible = view.visible_range();
        valid &= visible.first <= count - 1 && count - 1 < visible.end;
        auto selected_rect = view.item_rect_global(ModelItemId::tab(selected_id));
        valid &= selected_rect.has_value();
        if (selected_rect.has_value()) {
            if (axis == TabStripView::Axis::Horizontal)
                valid &= selected_rect->width() >= view.presentation_options().active_tab_minimum_width;
            else
                valid &= selected_rect->height() >= view.presentation_options().vertical_item_height;
        }

        Optional<QRect> previous_rect;
        for (auto index = visible.first; index < visible.end; ++index) {
            auto rect = view.item_rect_global(ModelItemId::tab(static_cast<SessionTabId>(index + 1)));
            if (!rect.has_value()) {
                valid = false;
                continue;
            }
            if (previous_rect.has_value()) {
                if (axis == TabStripView::Axis::Horizontal)
                    valid &= previous_rect->right() < rect->left();
                else
                    valid &= previous_rect->bottom() < rect->top();
            }
            previous_rect = rect;
        }

        valid &= view.projection_content_extent() >= count * (axis == TabStripView::Axis::Horizontal ? 32u : static_cast<unsigned>(view.presentation_options().vertical_item_height));
        if (count == 1) {
            if (axis == TabStripView::Axis::Horizontal)
                valid &= view.horizontalScrollBar()->maximum() == 0;
            else
                valid &= view.verticalScrollBar()->maximum() == 0;
        }
        if (count == 42) {
            if (axis == TabStripView::Axis::Horizontal)
                valid &= view.horizontalScrollBar()->maximum() > 0;
            else
                valid &= view.verticalScrollBar()->maximum() > 0;
        }
        if (exercise_close && selected_rect.has_value()) {
            Optional<ModelItemId> close_request;
            view.set_on_close_requested([&](auto item) { close_request = item; });
            auto global_position = QPoint(selected_rect->right() - 17, selected_rect->center().y());
            auto local_position = view.viewport()->mapFromGlobal(global_position);
            valid &= view.viewport()->rect().contains(local_position);
            QMouseEvent press(QEvent::MouseButtonPress, QPointF(local_position), QPointF(local_position), QPointF(global_position), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(view.viewport(), &press);
            QMouseEvent release(QEvent::MouseButtonRelease, QPointF(local_position), QPointF(local_position), QPointF(global_position), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(view.viewport(), &release);
            valid &= close_request.has_value() && close_request.value() == ModelItemId::tab(selected_id);
        }
        return valid;
    };

    for (size_t count = 1; count <= 42; ++count) {
        TabModel roots;
        Vector<TabModelRecord> root_records;
        Vector<TabModelRecord> child_records;
        Vector<SessionTabId> child_ids;
        root_records.ensure_capacity(count);
        child_records.ensure_capacity(count);
        child_ids.ensure_capacity(count);
        for (size_t index = 1; index <= count; ++index) {
            auto id = static_cast<SessionTabId>(index);
            root_records.append({ .id = id, .window_id = 1, .title = "Root tab"_string, .url = strip_test_url() });
            child_records.append({ .id = id, .window_id = 1, .title = "Child tab"_string, .url = strip_test_url() });
            child_ids.append(id);
        }
        MUST(roots.insert_tabs(move(root_records)));

        TabModel children;
        MUST(children.insert_tabs(move(child_records)));
        if (count == 1) {
            // The native bulk grouping operation requires at least two leaves. Create a real
            // empty stack first, then move its one leaf into it through the ordinary model API.
            MUST(children.create_stack({ .id = StackId { 500 }, .window_id = 1, .name = "Child lane"_string }));
            MUST(children.move_items({ ModelItemId::tab(1) }, 1, StackId { 500 }, 0));
        } else {
            MUST(children.create_stack_with_tabs({ .id = StackId { 500 }, .window_id = 1, .name = "Child lane"_string }, move(child_ids)));
        }

        EXPECT(verify_projection(roots, {}, TabStripView::Axis::Horizontal, count, count == 42));
        EXPECT(verify_projection(roots, {}, TabStripView::Axis::Vertical, count, count == 42));
        EXPECT(verify_projection(children, StackId { 500 }, TabStripView::Axis::Horizontal, count, count == 42));
        EXPECT(verify_projection(children, StackId { 500 }, TabStripView::Axis::Vertical, count, count == 42));
    }
}

TEST_CASE(crowded_horizontal_tabs_keep_a_clickable_favicon_and_optional_close_slot)
{
    TabModel model;
    Vector<TabModelRecord> records;
    for (SessionTabId id = 1; id <= 40; ++id)
        records.append({ .id = id, .window_id = 1, .title = id % 2 ? " "_string : "Visible tab"_string, .url = strip_test_url(), .lifecycle = TabLifecycle::Live });
    MUST(model.insert_tabs(move(records)));
    Ladybird::TabStripView view(model, 1);
    view.resize(480, 40);
    view.show();
    view.set_selected(ModelItemId::tab(2));
    QApplication::processEvents();
    Ladybird::TabStripView::PresentationOptions options;
    EXPECT(!options.reserve_close_space);
    for (int width : { 16, 32 }) {
        view.set_selected(ModelItemId::tab(2));
        options.reserve_close_space = width == 32;
        view.set_presentation_options(options);
        auto first = view.item_rect_global(ModelItemId::tab(3));
        auto next = view.item_rect_global(ModelItemId::tab(4));
        ASSERT(first.has_value() && next.has_value());
        EXPECT_EQ(first->width(), width);
        EXPECT_EQ(next->width(), width);
        EXPECT_EQ(next->left(), first->right() + 1);
        auto point = first->topLeft() + QPoint(8, first->height() / 2);
        auto local = view.viewport()->mapFromGlobal(point);
        QMouseEvent hover(QEvent::MouseMove, QPointF(local), QPointF(point), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(view.viewport(), &hover);
        EXPECT(view.item_rect_global(ModelItemId::tab(4)) == next);
        size_t activated = 0;
        view.set_on_activate([&](auto item) { activated = item.value; });
        view.set_on_close_requested([](auto) { EXPECT(false); });
        for (auto type : { QEvent::MouseButtonPress, QEvent::MouseButtonRelease }) {
            QMouseEvent event(type, QPointF(local), QPointF(point), Qt::LeftButton, type == QEvent::MouseButtonPress ? Qt::LeftButton : Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(view.viewport(), &event);
        }
        EXPECT_EQ(activated, 3u);
    }
}

TEST_CASE(close_control_is_a_distinct_accessible_action_and_horizontal_overflow_keeps_viewport)
{
    TabModel model;
    Vector<TabModelRecord> records;
    for (SessionTabId id = 1; id <= 8; ++id)
        records.append({ .id = id, .window_id = 1, .title = "Visible tab"_string, .url = strip_test_url(), .lifecycle = TabLifecycle::Live });
    MUST(model.insert_tabs(move(records)));

    Ladybird::TabStripView view(model, 1);
    Ladybird::TabStripView::PresentationOptions reserved;
    reserved.reserve_close_space = true;
    view.set_presentation_options(reserved);
    view.resize(260, 40);
    view.show();
    view.set_selected(ModelItemId::tab(1));
    size_t activations = 0;
    size_t closes = 0;
    Vector<ModelItemId> closed_items;
    view.set_on_activate([&](auto) { ++activations; });
    view.set_on_close_requested([&](auto item) { closed_items.append(item); ++closes; });
    QApplication::processEvents();

    auto first_rect = view.item_rect_global(ModelItemId::tab(1));
    ASSERT(first_rect.has_value());
    auto close_point = view.viewport()->mapFromGlobal(QPoint(first_rect->right() - 17, first_rect->center().y()));
    auto global = view.viewport()->mapToGlobal(close_point);
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(close_point), QPointF(close_point), QPointF(global), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(view.viewport(), &press);
    QMouseEvent release(QEvent::MouseButtonRelease, QPointF(close_point), QPointF(close_point), QPointF(global), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(view.viewport(), &release);
    EXPECT_EQ(closes, 1u);
    EXPECT_EQ(closed_items[0], ModelItemId::tab(1));
    EXPECT_EQ(activations, 0u);

    auto second_rect = view.item_rect_global(ModelItemId::tab(2));
    ASSERT(second_rect.has_value());
    auto second_close_global = QPoint(second_rect->right() - 7, second_rect->center().y());
    auto second_close_point = view.viewport()->mapFromGlobal(second_close_global);
    auto second_close_local_global = view.viewport()->mapToGlobal(second_close_point);
    QMouseEvent hover(QEvent::MouseMove, QPointF(second_close_point), QPointF(second_close_point), QPointF(second_close_local_global), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
    auto third_rect_before_hover = view.item_rect_global(ModelItemId::tab(3));
    auto extent_before_hover = view.projection_content_extent();
    QApplication::sendEvent(view.viewport(), &hover);
    EXPECT(view.item_rect_global(ModelItemId::tab(2)) == second_rect);
    EXPECT(view.item_rect_global(ModelItemId::tab(3)) == third_rect_before_hover);
    EXPECT_EQ(view.projection_content_extent(), extent_before_hover);
    auto selected_rect = view.item_rect_global(ModelItemId::tab(1));
    ASSERT(selected_rect.has_value());
    EXPECT(selected_rect->width() >= 60);
    EXPECT(second_rect->width() >= 32);
    EXPECT(view.projection_content_extent() >= 8u * 32u);
    second_close_global = QPoint(second_rect->right() - 7, second_rect->center().y());
    second_close_point = view.viewport()->mapFromGlobal(second_close_global);
    second_close_local_global = view.viewport()->mapToGlobal(second_close_point);
    QMouseEvent hover_press(QEvent::MouseButtonPress, QPointF(second_close_point), QPointF(second_close_point), QPointF(second_close_local_global), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(view.viewport(), &hover_press);
    QMouseEvent hover_release(QEvent::MouseButtonRelease, QPointF(second_close_point), QPointF(second_close_point), QPointF(second_close_local_global), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(view.viewport(), &hover_release);
    EXPECT_EQ(closes, 2u);
    EXPECT_EQ(closed_items[1], ModelItemId::tab(2));
    EXPECT_EQ(activations, 0u);

    auto* list = QAccessible::queryAccessibleInterface(&view);
    ASSERT(list && list->childCount() > 0);
    auto* tab_interface = list->child(0);
    ASSERT(tab_interface);
    auto* actions = static_cast<QAccessibleActionInterface*>(tab_interface->interface_cast(QAccessible::ActionInterface));
    ASSERT(actions);
    EXPECT(actions->actionNames().contains(QStringLiteral("Close tab")));

    auto full_height = view.viewport()->height();
    EXPECT(view.horizontalScrollBar()->maximum() > 0);
    EXPECT(!view.horizontalScrollBar()->isVisible());
    EXPECT(view.projection_content_extent() >= 7u * 32u + 60u);
    EXPECT(first_rect->width() >= 60);
    EXPECT(full_height >= 36);
    EXPECT(view.accessibleDescription().contains(QStringLiteral("edge arrows")));
    view.ensure_visible(ModelItemId::tab(8));
    EXPECT(view.horizontalScrollBar()->value() > 0);
    EXPECT(view.item_rect_global(ModelItemId::tab(8)).has_value());
    auto before_edge_scroll = view.horizontalScrollBar()->value();
    auto before_edge_scroll_maximum = view.horizontalScrollBar()->maximum();
    QPoint edge_point(2, view.viewport()->height() / 2);
    auto edge_global = view.viewport()->mapToGlobal(edge_point);
    auto item_under_edge_before_hover = view.item_at(edge_point);
    QMouseEvent edge_hover(QEvent::MouseMove, QPointF(edge_point), QPointF(edge_point), QPointF(edge_global), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(view.viewport(), &edge_hover);
    auto item_under_edge = view.item_at(edge_point);
    EXPECT(item_under_edge.has_value() && item_under_edge == item_under_edge_before_hover);
    EXPECT_EQ(view.horizontalScrollBar()->value(), before_edge_scroll);
    EXPECT_EQ(view.horizontalScrollBar()->maximum(), before_edge_scroll_maximum);
    auto scroll_before_edge_click = view.horizontalScrollBar()->value();
    EXPECT_EQ(view.toolTip(), QStringLiteral("Scroll to earlier tabs"));
    QMouseEvent edge_press(QEvent::MouseButtonPress, QPointF(edge_point), QPointF(edge_point), QPointF(edge_global), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(view.viewport(), &edge_press);
    QMouseEvent edge_release(QEvent::MouseButtonRelease, QPointF(edge_point), QPointF(edge_point), QPointF(edge_global), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(view.viewport(), &edge_release);
    EXPECT(view.horizontalScrollBar()->value() < scroll_before_edge_click);

    Ladybird::TabStripView::PresentationOptions options;
    options.close_button_side = Ladybird::TabStripView::CloseButtonSide::Left;
    options.overflow_mode = Ladybird::TabStripView::OverflowMode::FixedWidthScroll;
    view.set_presentation_options(options);
    EXPECT_EQ(view.projection_content_extent(), 8u * 184u);
    view.ensure_visible(ModelItemId::tab(1));
    auto first_after_scroll = view.item_rect_global(ModelItemId::tab(1));
    ASSERT(first_after_scroll.has_value());
    close_point = view.viewport()->mapFromGlobal(QPoint(first_after_scroll->left() + 17, first_after_scroll->center().y()));
    global = view.viewport()->mapToGlobal(close_point);
    QMouseEvent left_press(QEvent::MouseButtonPress, QPointF(close_point), QPointF(close_point), QPointF(global), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(view.viewport(), &left_press);
    QMouseEvent left_release(QEvent::MouseButtonRelease, QPointF(close_point), QPointF(close_point), QPointF(global), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(view.viewport(), &left_release);
    EXPECT_EQ(closes, 3u);
    EXPECT_EQ(closed_items[2], ModelItemId::tab(1));
    EXPECT_EQ(activations, 0u);

    options.close_button_policy = Ladybird::TabStripView::CloseButtonPolicy::Always;
    options.reserve_close_space = true;
    options.active_tab_minimum_width = 132;
    options.close_button_side = Ladybird::TabStripView::CloseButtonSide::Right;
    options.overflow_mode = Ladybird::TabStripView::OverflowMode::ShrinkThenScroll;
    view.set_presentation_options(options);
    auto selected_minimum = view.item_rect_global(ModelItemId::tab(1));
    auto inactive_width = view.item_rect_global(ModelItemId::tab(3));
    ASSERT(selected_minimum.has_value() && inactive_width.has_value());
    EXPECT(selected_minimum->width() >= 132);
    EXPECT(inactive_width->width() >= 32);
    EXPECT(inactive_width->width() < 132);
}

TEST_CASE(selected_stack_headers_use_subtle_surface_and_representative_favicon)
{
    TabModel model;
    MUST(model.create_stack({ .id = { 85 }, .window_id = 1, .name = "Research"_string }));
    MUST(model.insert_tab({ .id = 1, .window_id = 1, .parent_stack = StackId { 85 }, .title = "Cached page"_string, .url = strip_test_url() }));
    MUST(model.create_stack({ .id = { 86 }, .window_id = 1, .name = "No favicon"_string }));
    MUST(model.insert_tab({ .id = 2, .window_id = 1, .parent_stack = StackId { 86 }, .title = "No icon"_string, .url = strip_test_url() }));

    Ladybird::TabStripView view(model, 1);
    view.set_projection(Ladybird::TabStripView::Axis::Horizontal, {}, false);
    size_t icon_requests = 0;
    QPixmap favicon(16, 16);
    favicon.fill(Qt::red);
    view.set_icon_provider([&](SessionTabId id) {
        ++icon_requests;
        return id == 1 ? QIcon(favicon) : QIcon {};
    });
    view.set_selected(ModelItemId::stack({ 85 }));
    view.resize(320, 40);
    view.show();
    QApplication::processEvents();

    auto image = QImage(view.viewport()->size(), QImage::Format_ARGB32_Premultiplied);
    view.viewport()->render(&image);
    EXPECT(icon_requests > 0);

    auto rect = view.item_rect_global(ModelItemId::stack({ 85 }));
    EXPECT(rect.has_value());
    if (rect.has_value()) {
        auto local = QRect(view.viewport()->mapFromGlobal(rect->topLeft()), rect->size());
        auto surface = image.pixelColor(local.left() + 4, local.center().y());
        EXPECT(surface != view.palette().color(QPalette::Highlight));
    }

    auto no_icon_rect = view.item_rect_global(ModelItemId::stack({ 86 }));
    EXPECT(no_icon_rect.has_value());
    if (no_icon_rect.has_value()) {
        auto local = QRect(view.viewport()->mapFromGlobal(no_icon_rect->topLeft()), no_icon_rect->size());
        auto icon_region = QRect(local.left() + 10, local.center().y() - 8, 16, 16).intersected(image.rect());
        auto base = view.palette().color(QPalette::Base);
        bool fallback_has_pixels = false;
        for (int y = icon_region.top(); y <= icon_region.bottom(); ++y) {
            for (int x = icon_region.left(); x <= icon_region.right(); ++x) {
                if (image.pixelColor(x, y) != base)
                    fallback_has_pixels = true;
            }
        }
        EXPECT(fallback_has_pixels);
    }
}

TEST_CASE(tabs_below_toolbar_have_square_top_and_rounded_bottom_corners)
{
    TabModel model;
    MUST(model.insert_tab({ .id = 1, .window_id = 1, .title = "Active"_string, .url = strip_test_url() }));

    Ladybird::TabStripView view(model, 1);
    view.set_projection(Ladybird::TabStripView::Axis::Horizontal, {}, false);
    view.resize(240, 40);
    view.set_selected(ModelItemId::tab(1));
    view.show();
    QApplication::processEvents();

    auto rect = view.item_rect_global(ModelItemId::tab(1));
    EXPECT(rect.has_value());
    if (!rect.has_value())
        return;
    QImage image(view.viewport()->size(), QImage::Format_ARGB32_Premultiplied);
    view.viewport()->render(&image);
    auto local = QRect(view.viewport()->mapFromGlobal(rect->topLeft()), rect->size());
    auto edge_x = local.center().x();
    auto highlight = view.palette().color(QPalette::Highlight);
    auto tabs_below = view.presentation_options();
    tabs_below.tabs_on_top = false;
    view.set_presentation_options(tabs_below);
    view.viewport()->render(&image);
    EXPECT_EQ(image.pixelColor(local.left() + 2, local.top() + 1), highlight);
    EXPECT_EQ(image.pixelColor(local.left() + 2, local.bottom() - 2), view.palette().color(QPalette::Base));

    tabs_below.tabs_on_top = true;
    view.set_presentation_options(tabs_below);
    view.viewport()->render(&image);
    EXPECT_EQ(image.pixelColor(edge_x, local.bottom() - 1), highlight);
}

TEST_CASE(dense_inactive_and_selected_tabs_keep_titles_visible_with_favicons)
{
    TabModel model;
    MUST(model.insert_tabs({
        { .id = 1, .window_id = 1, .title = "Dormant page"_string, .url = strip_test_url() },
        { .id = 2, .window_id = 1, .title = "Other dormant page"_string, .url = strip_test_url() },
        { .id = 3, .window_id = 1, .title = "Active page"_string, .url = strip_test_url() },
    }));

    Ladybird::TabStripView view(model, 1);
    Ladybird::TabStripView::PresentationOptions options;
    options.preferred_horizontal_item_width = 184;
    options.active_tab_minimum_width = 60;
    options.close_button_policy = Ladybird::TabStripView::CloseButtonPolicy::SelectedOrHover;
    options.compact_tab_titles = false;
    view.set_presentation_options(options);
    view.resize(210, 38);
    QPixmap favicon(16, 16);
    favicon.fill(Qt::red);
    view.set_icon_provider([&](auto) { return QIcon(favicon); });
    view.set_projection(Ladybird::TabStripView::Axis::Horizontal, {}, false);
    view.set_selected(ModelItemId::tab(3));
    view.show();
    QApplication::processEvents();

    auto image = QImage(view.viewport()->size(), QImage::Format_ARGB32_Premultiplied);
    view.viewport()->render(&image);
    auto has_title_pixels = [&](ModelItemId item, bool selected) {
        auto global_rect = view.item_rect_global(item);
        if (!global_rect.has_value())
            return false;
        QRect item_rect { view.viewport()->mapFromGlobal(global_rect->topLeft()), global_rect->size() };
        item_rect = item_rect.intersected(image.rect());
        if (item_rect.isEmpty())
            return false;
        auto text_left = max(item_rect.left() + 8, image.rect().left());
        auto text_right = min(item_rect.left() + global_rect->width() - (selected ? 30 : 5), image.rect().right());
        auto background = view.palette().color(selected ? QPalette::Highlight : QPalette::Base);
        for (int y = max(item_rect.top() + 3, image.rect().top()); y <= min(item_rect.bottom() - 3, image.rect().bottom()); ++y) {
            for (int x = text_left; x <= text_right; ++x) {
                auto pixel = image.pixelColor(x, y);
                bool favicon_pixel = pixel.red() > pixel.green() + 40 && pixel.red() > pixel.blue() + 40;
                auto color_distance = qAbs(pixel.red() - background.red())
                    + qAbs(pixel.green() - background.green())
                    + qAbs(pixel.blue() - background.blue());
                if (!favicon_pixel && color_distance > 40)
                    return true;
            }
        }
        return false;
    };

    EXPECT(has_title_pixels(ModelItemId::tab(2), false));
    EXPECT(has_title_pixels(ModelItemId::tab(3), true));
}

TEST_CASE(drag_preview_uses_leaf_favicon_and_stack_count)
{
    TabModel model;
    MUST(model.create_stack({ .id = { 90 }, .window_id = 1, .name = "Research"_string }));
    MUST(model.insert_tabs({
        { .id = 1, .window_id = 1, .parent_stack = StackId { 90 }, .title = "First"_string, .url = strip_test_url() },
        { .id = 2, .window_id = 1, .parent_stack = StackId { 90 }, .title = "Second"_string, .url = strip_test_url() },
    }));
    MUST(model.restore_stack_last_active({ 90 }, Optional<SessionTabId> { 2 }));
    Ladybird::TabStripView view(model, 1);
    QPixmap favicon(16, 16);
    favicon.fill(Qt::red);
    view.set_icon_provider([&](auto) { return QIcon(favicon); });
    QPoint hot_spot;
    auto preview = view.drag_preview(ModelItemId::stack({ 90 }), hot_spot);
    ASSERT(!preview.isNull());
    auto device_ratio = preview.devicePixelRatio();
    auto image = preview.toImage();
    auto card_center_y = image.height() - qRound(24 * device_ratio);
    EXPECT_EQ(image.pixelColor(qRound(24 * device_ratio), qRound(24 * device_ratio)), QColor(Qt::transparent));
    EXPECT_EQ(image.pixelColor(qRound(24 * device_ratio), card_center_y), QColor(Qt::red));
    EXPECT_EQ(image.pixelColor(qRound(212 * device_ratio), card_center_y), view.palette().color(QPalette::Highlight));
}

TEST_CASE(sleep_glyph_overlays_favicon_in_normal_and_narrow_tabs)
{
    TabModel model;
    MUST(model.insert_tabs({
        { .id = 1, .window_id = 1, .title = "Sleeping page"_string, .url = strip_test_url(), .lifecycle = TabLifecycle::Dormant },
        { .id = 2, .window_id = 1, .title = "Live page"_string, .url = strip_test_url(), .lifecycle = TabLifecycle::Live },
    }));

    Ladybird::TabStripView view(model, 1);
    Ladybird::TabStripView::PresentationOptions options;
    options.preferred_horizontal_item_width = 140;
    options.active_tab_minimum_width = 50;
    options.reduced_emojis = true;
    options.dim_hibernated_tabs = false;
    view.set_presentation_options(options);
    QPixmap favicon(16, 16);
    favicon.fill(Qt::red);
    view.set_icon_provider([&](auto) { return QIcon(favicon); });
    view.set_projection(Ladybird::TabStripView::Axis::Horizontal, {}, false);
    view.show();

    for (auto width : { 280, 90 }) {
        view.resize(width, 32);
        QApplication::processEvents();
        auto global_rect = view.item_rect_global(ModelItemId::tab(1));
        ASSERT(global_rect.has_value());
        QRect item_rect { view.viewport()->mapFromGlobal(global_rect->topLeft()), global_rect->size() };
        auto image = QImage(view.viewport()->size(), QImage::Format_ARGB32_Premultiplied);
        view.viewport()->render(&image);

        // Compare the sleeping and live favicons without depending on glyph metrics.
        auto live = view.item_rect_global(ModelItemId::tab(2));
        ASSERT(live.has_value());
        auto offset = live->left() - global_rect->left();
        int red_pixels = 0;
        int glyph_pixels = 0;
        for (int y = item_rect.center().y() - 8; y < item_rect.center().y() + 8; ++y) {
            for (int x = item_rect.left(); x <= item_rect.right(); ++x) {
                if (image.pixelColor(x + offset, y) != QColor(Qt::red))
                    continue;
                if (image.pixelColor(x, y) == QColor(Qt::red))
                    ++red_pixels;
                else
                    ++glyph_pixels;
            }
        }
        EXPECT(red_pixels > 0);
        EXPECT(glyph_pixels > 0);
    }
}

TEST_CASE(selection_keyboard_and_close_callbacks_use_stable_ids)
{
    TabModel model;
    MUST(model.create_stack({ .id = { 80 }, .window_id = 1, .name = "group"_string }));
    MUST(model.insert_tabs({
        { .id = 1, .window_id = 1, .parent_stack = StackId { 80 }, .url = strip_test_url() },
        { .id = 2, .window_id = 1, .parent_stack = StackId { 80 }, .url = strip_test_url() },
        { .id = 3, .window_id = 2, .url = strip_test_url() },
    }));

    Ladybird::TabStripView view(model, 1);
    view.set_projection(Ladybird::TabStripView::Axis::Vertical);
    view.resize(360, 200);
    view.show();
    QApplication::processEvents();
    view.set_selected(ModelItemId::tab(1));
    Vector<ModelItemId> activated;
    Optional<ModelItemId> closed;
    Optional<ModelItemId> context_requested;
    view.set_on_activate([&](auto id) { activated.append(id); });
    view.set_on_close_requested([&](auto id) { closed = id; });
    view.set_on_context_requested([&](auto id, auto) { context_requested = id; });
    view.setFocus();

    view.set_selected(ModelItemId::tab(3));
    EXPECT(!view.selected().has_value());
    view.set_selected(ModelItemId::tab(1));

    QKeyEvent next(QEvent::KeyPress, Qt::Key_Down, Qt::NoModifier);
    QApplication::sendEvent(&view, &next);
    EXPECT(view.focus_id().has_value() && *view.focus_id() == ModelItemId::tab(2));
    QKeyEvent keypad_enter(QEvent::KeyPress, Qt::Key_Enter, Qt::NoModifier);
    auto keypad_enter_delivered = QApplication::sendEvent(&view, &keypad_enter);
    EXPECT(keypad_enter_delivered);
    EXPECT_EQ(activated.size(), 1u);
    if (activated.size() == 1)
        EXPECT_EQ(activated[0], ModelItemId::tab(2));
    activated.clear();
    QKeyEvent return_key(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
    auto return_delivered = QApplication::sendEvent(&view, &return_key);
    EXPECT(return_delivered);
    EXPECT_EQ(activated.size(), 1u);
    if (activated.size() == 1)
        EXPECT_EQ(activated[0], ModelItemId::tab(2));
    QKeyEvent close(QEvent::KeyPress, Qt::Key_Delete, Qt::NoModifier);
    QApplication::sendEvent(&view, &close);
    EXPECT(closed.has_value() && *closed == ModelItemId::tab(2));

    view.set_selected(ModelItemId::tab(1));
    QMouseEvent context(QEvent::MouseButtonPress, QPointF(12, 74), QPointF(12, 74), QPointF(12, 74), Qt::RightButton, Qt::RightButton, Qt::NoModifier);
    QApplication::sendEvent(view.viewport(), &context);
    EXPECT(context_requested.has_value() && *context_requested == ModelItemId::tab(2));
    EXPECT(view.selected().has_value() && *view.selected() == ModelItemId::tab(1));
    QMouseEvent close_middle(QEvent::MouseButtonPress, QPointF(12, 74), QPointF(12, 74), QPointF(12, 74), Qt::MiddleButton, Qt::MiddleButton, Qt::NoModifier);
    QApplication::sendEvent(view.viewport(), &close_middle);
    EXPECT(closed.has_value() && *closed == ModelItemId::tab(2));
    activated.clear();
    QMouseEvent stack_header_click(QEvent::MouseButtonPress, QPointF(8, 10), QPointF(8, 10), QPointF(8, 10), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(view.viewport(), &stack_header_click);
    QMouseEvent stack_header_release(QEvent::MouseButtonRelease, QPointF(8, 10), QPointF(8, 10), QPointF(8, 10), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(view.viewport(), &stack_header_release);
    EXPECT(activated.size() == 1 && activated[0] == ModelItemId::stack({ 80 }));
}

TEST_CASE(keyboard_context_menu_uses_focused_visible_stable_item)
{
    TabModel model;
    MUST(model.create_stack({ .id = { 82 }, .window_id = 1, .name = "keyboard context"_string }));
    MUST(model.insert_tabs({
        { .id = 1, .window_id = 1, .parent_stack = StackId { 82 }, .url = strip_test_url() },
        { .id = 2, .window_id = 1, .parent_stack = StackId { 82 }, .url = strip_test_url() },
    }));

    Ladybird::TabStripView view(model, 1);
    view.set_projection(Ladybird::TabStripView::Axis::Vertical);
    view.resize(360, 120);
    view.show();
    QApplication::processEvents();

    Optional<ModelItemId> requested_item;
    Optional<QPoint> requested_position;
    size_t activations = 0;
    view.set_on_context_requested([&](auto item, auto position) {
        requested_item = item;
        requested_position = position;
    });
    view.set_on_activate([&](auto) { ++activations; });

    view.setFocus();
    view.set_selected(ModelItemId::tab(2));
    QKeyEvent shift_f10(QEvent::KeyPress, Qt::Key_F10, Qt::ShiftModifier);
    QApplication::sendEvent(&view, &shift_f10);
    EXPECT(shift_f10.isAccepted());
    EXPECT(requested_item.has_value() && *requested_item == ModelItemId::tab(2));
    auto item_rect = view.item_rect_global(ModelItemId::tab(2));
    EXPECT(item_rect.has_value());
    if (item_rect.has_value() && requested_position.has_value())
        EXPECT(item_rect->contains(requested_position.value()));
    EXPECT_EQ(activations, 0u);

    requested_item.clear();
    requested_position.clear();
    view.set_selected(ModelItemId::stack({ 82 }));
    QKeyEvent menu_key(QEvent::KeyPress, Qt::Key_Menu, Qt::NoModifier);
    QApplication::sendEvent(&view, &menu_key);
    EXPECT(menu_key.isAccepted());
    EXPECT(requested_item.has_value() && *requested_item == ModelItemId::stack({ 82 }));
    EXPECT_EQ(activations, 0u);

    // A focused editor owns its context-menu shortcut even if a key event is
    // delivered to the strip by a parent shortcut/test adapter.
    QLineEdit editor(&view);
    editor.show();
    editor.setFocus();
    EXPECT(QApplication::focusWidget() == &editor);
    requested_item.clear();
    QKeyEvent editor_menu(QEvent::KeyPress, Qt::Key_Menu, Qt::NoModifier);
    QApplication::sendEvent(&view, &editor_menu);
    EXPECT(!requested_item.has_value());
}

TEST_CASE(keyboard_reorder_requests_one_step_for_focused_unpinned_leaf)
{
    TabModel model;
    MUST(model.insert_tabs({
        { .id = 1, .window_id = 1, .url = strip_test_url() },
        { .id = 2, .window_id = 1, .url = strip_test_url() },
        { .id = 3, .window_id = 1, .url = strip_test_url() },
        { .id = 4, .window_id = 1, .url = strip_test_url(), .pinned = true },
    }));

    Ladybird::TabStripView view(model, 1);
    view.resize(500, 40);
    view.show();
    QApplication::processEvents();
    view.setFocus();
    view.set_selected(ModelItemId::tab(2));

    Optional<ModelItemId> requested_item;
    Optional<int> requested_direction;
    size_t activations = 0;
    view.set_on_reorder_requested([&](auto item, int direction) {
        requested_item = item;
        requested_direction = direction;
    });
    view.set_on_activate([&](auto) { ++activations; });

    QKeyEvent earlier(QEvent::KeyPress, Qt::Key_PageUp, Qt::ControlModifier | Qt::ShiftModifier);
    QApplication::sendEvent(&view, &earlier);
    EXPECT(earlier.isAccepted());
    EXPECT(requested_item.has_value() && *requested_item == ModelItemId::tab(2));
    EXPECT(requested_direction.has_value() && requested_direction.value() == -1);

    requested_item.clear();
    requested_direction.clear();
    QKeyEvent later(QEvent::KeyPress, Qt::Key_PageDown, Qt::ControlModifier | Qt::ShiftModifier);
    QApplication::sendEvent(&view, &later);
    EXPECT(later.isAccepted());
    EXPECT(requested_item.has_value() && *requested_item == ModelItemId::tab(2));
    EXPECT(requested_direction.has_value() && requested_direction.value() == 1);

    requested_item.clear();
    requested_direction.clear();
    view.set_selected(ModelItemId::tab(4));
    QKeyEvent pinned(QEvent::KeyPress, Qt::Key_PageDown, Qt::ControlModifier | Qt::ShiftModifier);
    QApplication::sendEvent(&view, &pinned);
    EXPECT(pinned.isAccepted());
    EXPECT(!requested_item.has_value());
    EXPECT(!requested_direction.has_value());

    requested_item.clear();
    requested_direction.clear();
    QKeyEvent ordinary_switch(QEvent::KeyPress, Qt::Key_PageDown, Qt::ControlModifier);
    QApplication::sendEvent(&view, &ordinary_switch);
    EXPECT(!requested_item.has_value());
    EXPECT_EQ(activations, 0u);
}

TEST_CASE(ctrl_and_shift_select_visible_sibling_tabs_without_activation)
{
    TabModel model;
    MUST(model.create_stack({ .id = { 81 }, .window_id = 1, .name = "selection group"_string }));
    MUST(model.insert_tabs({
        { .id = 1, .window_id = 1, .parent_stack = StackId { 81 }, .url = strip_test_url() },
        { .id = 2, .window_id = 1, .parent_stack = StackId { 81 }, .url = strip_test_url() },
        { .id = 3, .window_id = 1, .parent_stack = StackId { 81 }, .url = strip_test_url() },
        { .id = 4, .window_id = 1, .parent_stack = StackId { 81 }, .url = strip_test_url(), .pinned = true },
    }));
    Ladybird::TabStripView view(model, 1);
    view.set_projection(Ladybird::TabStripView::Axis::Horizontal, StackId { 81 }, false);
    view.resize(900, 40);
    view.show();
    QApplication::processEvents();
    size_t activations = 0;
    view.set_on_activate([&](auto) { ++activations; });
    auto send_mouse_button = [&](QEvent::Type type, int x, Qt::KeyboardModifiers modifiers) {
        QPoint point { x, view.viewport()->height() / 2 };
        auto global = view.viewport()->mapToGlobal(point);
        auto buttons = type == QEvent::MouseButtonPress ? Qt::LeftButton : Qt::NoButton;
        QMouseEvent event(type, QPointF(point), QPointF(point), QPointF(global), Qt::LeftButton, buttons, modifiers);
        QApplication::sendEvent(view.viewport(), &event);
    };
    auto click = [&](int x, Qt::KeyboardModifiers modifiers) {
        send_mouse_button(QEvent::MouseButtonPress, x, modifiers);
        send_mouse_button(QEvent::MouseButtonRelease, x, modifiers);
    };

    click(90, Qt::ControlModifier);
    EXPECT_EQ(view.selected_tab_ids(), (Vector<SessionTabId> { 1 }));
    click(460, Qt::ShiftModifier);
    EXPECT_EQ(view.selected_tab_ids(), (Vector<SessionTabId> { 1, 2, 3 }));
    click(645, Qt::ControlModifier);
    EXPECT_EQ(view.selected_tab_ids(), (Vector<SessionTabId> { 1, 2, 3 })); // Pinned tabs cannot enter a multiselection.
    EXPECT_EQ(activations, 0u);

    send_mouse_button(QEvent::MouseButtonPress, 90, Qt::NoModifier);
    EXPECT_EQ(view.selected_tab_ids(), (Vector<SessionTabId> { 1, 2, 3 })); // A drag can start from this press.
    send_mouse_button(QEvent::MouseButtonRelease, 90, Qt::NoModifier);
    EXPECT_EQ(activations, 1u);
    EXPECT(view.selected_tab_ids().is_empty());
}

TEST_CASE(ctrl_space_toggles_focused_unpinned_leaf_selection_without_activation)
{
    TabModel model;
    MUST(model.create_stack({ .id = { 81 }, .window_id = 1, .name = "keyboard selection group"_string }));
    MUST(model.insert_tabs({
        { .id = 1, .window_id = 1, .url = strip_test_url() },
        { .id = 2, .window_id = 1, .url = strip_test_url() },
        { .id = 3, .window_id = 1, .url = strip_test_url() },
        { .id = 4, .window_id = 1, .url = strip_test_url(), .pinned = true },
    }));

    Ladybird::TabStripView view(model, 1);
    view.set_projection(Ladybird::TabStripView::Axis::Horizontal, {}, false);
    view.resize(900, 40);
    view.show();
    QApplication::processEvents();
    size_t activations = 0;
    view.set_on_activate([&](auto) { ++activations; });
    view.set_selected(ModelItemId::tab(1));

    auto send_key = [&](int key, Qt::KeyboardModifiers modifiers) {
        QKeyEvent event(QEvent::KeyPress, key, modifiers);
        QApplication::sendEvent(&view, &event);
    };

    send_key(Qt::Key_Right, Qt::NoModifier);
    EXPECT(view.focus_id().has_value() && *view.focus_id() == ModelItemId::tab(2));
    EXPECT(view.selected().has_value() && *view.selected() == ModelItemId::tab(2));
    send_key(Qt::Key_Space, Qt::ControlModifier);
    EXPECT_EQ(view.selected_tab_ids(), (Vector<SessionTabId> { 2 }));
    EXPECT(view.selected().has_value() && *view.selected() == ModelItemId::tab(2));
    EXPECT_EQ(activations, 0u);

    send_key(Qt::Key_Space, Qt::ControlModifier);
    EXPECT(view.selected_tab_ids().is_empty());
    send_key(Qt::Key_Right, Qt::ShiftModifier);
    EXPECT_EQ(view.selected_tab_ids(), (Vector<SessionTabId> { 2, 3 }));
    send_key(Qt::Key_Space, Qt::ControlModifier);
    EXPECT_EQ(view.selected_tab_ids(), (Vector<SessionTabId> { 2 }));
    auto revision_before_escape = model.revision();
    send_key(Qt::Key_Escape, Qt::NoModifier);
    EXPECT(view.selected_tab_ids().is_empty());
    EXPECT(view.focus_id().has_value() && *view.focus_id() == ModelItemId::tab(3));
    EXPECT(view.selected().has_value() && *view.selected() == ModelItemId::tab(3));
    EXPECT_EQ(model.revision(), revision_before_escape);

    // Focus a pinned row; Ctrl+Space is consumed but does not add it.
    send_key(Qt::Key_Right, Qt::NoModifier);
    send_key(Qt::Key_Right, Qt::NoModifier);
    EXPECT(view.focus_id().has_value() && *view.focus_id() == ModelItemId::tab(4));
    send_key(Qt::Key_Space, Qt::ControlModifier);
    EXPECT(view.selected_tab_ids().is_empty());
    EXPECT_EQ(activations, 0u);

    view.set_selected(ModelItemId::stack({ 81 }));
    auto revision_before_space = model.revision();
    send_key(Qt::Key_Space, Qt::ControlModifier);
    send_key(Qt::Key_Space, Qt::NoModifier);
    EXPECT_EQ(model.revision(), revision_before_space);
    EXPECT_EQ(activations, 0u);
}

TEST_CASE(ctrl_a_selects_visible_unpinned_direct_siblings_only)
{
    TabModel model;
    MUST(model.create_stack({ .id = { 80 }, .window_id = 1, .name = "outer"_string }));
    MUST(model.create_stack({ .id = { 81 }, .window_id = 1, .parent_stack = StackId { 80 }, .name = "nested"_string }));
    MUST(model.insert_tabs({
        { .id = 1, .window_id = 1, .parent_stack = StackId { 80 }, .url = strip_test_url() },
        { .id = 2, .window_id = 1, .parent_stack = StackId { 80 }, .url = strip_test_url() },
        { .id = 3, .window_id = 1, .parent_stack = StackId { 80 }, .url = strip_test_url(), .pinned = true },
        { .id = 4, .window_id = 1, .parent_stack = StackId { 81 }, .url = strip_test_url() },
        { .id = 5, .window_id = 1, .parent_stack = StackId { 81 }, .url = strip_test_url() },
        { .id = 6, .window_id = 1, .url = strip_test_url() },
        { .id = 7, .window_id = 2, .url = strip_test_url() },
    }));

    Ladybird::TabStripView view(model, 1);
    view.set_projection(Ladybird::TabStripView::Axis::Vertical, {}, true);
    view.resize(420, 200);
    view.show();
    QApplication::processEvents();
    size_t activations = 0;
    view.set_on_activate([&](auto) { ++activations; });
    view.set_selected(ModelItemId::tab(1));

    QKeyEvent select_root_siblings(QEvent::KeyPress, Qt::Key_A, Qt::ControlModifier);
    QApplication::sendEvent(&view, &select_root_siblings);
    EXPECT_EQ(view.selected_tab_ids(), (Vector<SessionTabId> { 1, 2 }));
    EXPECT(view.focus_id().has_value() && *view.focus_id() == ModelItemId::tab(1));
    EXPECT(view.selected().has_value() && *view.selected() == ModelItemId::tab(1));

    view.set_selected(ModelItemId::tab(4));
    QKeyEvent select_nested_siblings(QEvent::KeyPress, Qt::Key_A, Qt::ControlModifier);
    QApplication::sendEvent(&view, &select_nested_siblings);
    EXPECT_EQ(view.selected_tab_ids(), (Vector<SessionTabId> { 4, 5 }));

    // Pinned focus cannot replace the current multiselection.
    view.set_selected(ModelItemId::tab(3));
    QKeyEvent select_from_pinned(QEvent::KeyPress, Qt::Key_A, Qt::ControlModifier);
    QApplication::sendEvent(&view, &select_from_pinned);
    EXPECT_EQ(view.selected_tab_ids(), (Vector<SessionTabId> { 4, 5 }));

    // A stale/foreign focus is cleared by the normal selection repair and cannot select rows.
    view.clear_multi_selection();
    view.set_selected(ModelItemId::tab(7));
    EXPECT(!view.focus_id().has_value());
    QKeyEvent select_without_focus(QEvent::KeyPress, Qt::Key_A, Qt::ControlModifier);
    QApplication::sendEvent(&view, &select_without_focus);
    EXPECT(view.selected_tab_ids().is_empty());

    EXPECT_EQ(activations, 0u);
}

TEST_CASE(ctrl_a_is_not_consumed_for_an_editable_text_field)
{
    TabModel model;
    MUST(model.insert_tabs({
        { .id = 1, .window_id = 1, .url = strip_test_url() },
        { .id = 2, .window_id = 1, .url = strip_test_url() },
    }));
    Ladybird::TabStripView view(model, 1);
    view.set_projection(Ladybird::TabStripView::Axis::Horizontal, {}, false);
    QLineEdit editor(&view);
    editor.show();
    view.show();
    editor.setFocus();
    QApplication::processEvents();
    EXPECT(QApplication::focusWidget() == &editor);
    view.set_selected(ModelItemId::tab(1));
    QKeyEvent select_all(QEvent::KeyPress, Qt::Key_A, Qt::ControlModifier);
    QApplication::sendEvent(&view, &select_all);
    EXPECT(view.selected_tab_ids().is_empty());
}

TEST_CASE(shift_range_respects_pinned_tabs_and_skips_stack_headers)
{
    TabModel model;
    MUST(model.create_stack({ .id = { 81 }, .window_id = 1, .name = "outer selection group"_string }));
    MUST(model.insert_tabs({
        { .id = 1, .window_id = 1, .parent_stack = StackId { 81 }, .url = strip_test_url() },
        { .id = 2, .window_id = 1, .parent_stack = StackId { 81 }, .url = strip_test_url(), .pinned = true },
        { .id = 3, .window_id = 1, .parent_stack = StackId { 81 }, .url = strip_test_url() },
    }));
    MUST(model.create_stack({ .id = { 82 }, .window_id = 1, .parent_stack = StackId { 81 }, .name = "intervening nested stack"_string }));
    MUST(model.insert_tabs({
        { .id = 4, .window_id = 1, .parent_stack = StackId { 81 }, .url = strip_test_url() },
        { .id = 5, .window_id = 1, .parent_stack = StackId { 82 }, .url = strip_test_url() },
    }));

    Ladybird::TabStripView view(model, 1);
    view.set_projection(Ladybird::TabStripView::Axis::Horizontal, StackId { 81 }, false);
    view.resize(900, 40);
    view.show();
    QApplication::processEvents();
    size_t activations = 0;
    view.set_on_activate([&](auto) { ++activations; });
    auto click = [&](SessionTabId id, Qt::KeyboardModifiers modifiers) {
        auto rect = view.item_rect_global(ModelItemId::tab(id));
        EXPECT(rect.has_value());
        if (!rect.has_value())
            return;
        auto point = view.viewport()->mapFromGlobal(rect->center());
        auto global = view.viewport()->mapToGlobal(point);
        QMouseEvent press(QEvent::MouseButtonPress, QPointF(point), QPointF(point), QPointF(global), Qt::LeftButton, Qt::LeftButton, modifiers);
        QApplication::sendEvent(view.viewport(), &press);
        QMouseEvent release(QEvent::MouseButtonRelease, QPointF(point), QPointF(point), QPointF(global), Qt::LeftButton, Qt::NoButton, modifiers);
        QApplication::sendEvent(view.viewport(), &release);
    };

    click(1, Qt::ControlModifier);
    EXPECT_EQ(view.selected_tab_ids(), (Vector<SessionTabId> { 1 }));
    click(3, Qt::ShiftModifier); // The interval crosses pinned tab 2.
    EXPECT_EQ(view.selected_tab_ids(), (Vector<SessionTabId> { 3 }));
    EXPECT(view.focus_id().has_value() && *view.focus_id() == ModelItemId::tab(3));

    view.clear_multi_selection();
    click(3, Qt::ControlModifier);
    EXPECT_EQ(view.selected_tab_ids(), (Vector<SessionTabId> { 3 }));
    click(4, Qt::ShiftModifier); // The interval crosses nested stack 82.
    EXPECT_EQ(view.selected_tab_ids(), (Vector<SessionTabId> { 3, 4 }));
    EXPECT(view.focus_id().has_value() && *view.focus_id() == ModelItemId::tab(4));
    EXPECT_EQ(activations, 0u);
}

TEST_CASE(modifier_selection_accessibility_focus_events_follow_updated_focus)
{
    TabModel model;
    MUST(model.create_stack({ .id = { 81 }, .window_id = 1, .name = "accessible selection group"_string }));
    MUST(model.insert_tabs({
        { .id = 1, .window_id = 1, .parent_stack = StackId { 81 }, .url = strip_test_url() },
        { .id = 2, .window_id = 1, .parent_stack = StackId { 81 }, .url = strip_test_url() },
        { .id = 3, .window_id = 1, .parent_stack = StackId { 81 }, .url = strip_test_url(), .pinned = true },
    }));

    Ladybird::TabStripView view(model, 1);
    view.set_projection(Ladybird::TabStripView::Axis::Horizontal, StackId { 81 }, false);
    view.resize(700, 40);
    view.show();
    view.setFocus(Qt::OtherFocusReason);
    QApplication::processEvents();
    auto* accessible = QAccessible::queryAccessibleInterface(&view);
    ASSERT(accessible);
    auto* first_tab = accessible->child(0);
    auto* second_tab = accessible->child(1);
    auto* pinned_tab = accessible->child(2);
    ASSERT(first_tab && second_tab && pinned_tab);

    auto click = [&](SessionTabId id, Qt::KeyboardModifiers modifiers) {
        auto rect = view.item_rect_global(ModelItemId::tab(id));
        EXPECT(rect.has_value());
        if (!rect.has_value())
            return;
        auto point = view.viewport()->mapFromGlobal(rect->center());
        auto global = view.viewport()->mapToGlobal(point);
        QMouseEvent press(QEvent::MouseButtonPress, QPointF(point), QPointF(point), QPointF(global), Qt::LeftButton, Qt::LeftButton, modifiers);
        QApplication::sendEvent(view.viewport(), &press);
        QMouseEvent release(QEvent::MouseButtonRelease, QPointF(point), QPointF(point), QPointF(global), Qt::LeftButton, Qt::NoButton, modifiers);
        QApplication::sendEvent(view.viewport(), &release);
    };

    AccessibleUpdateCapture capture;
    auto previous_handler = QAccessible::installUpdateHandler(capture_accessible_update);
    s_accessible_update_capture = &capture;
    capture.target_interface = first_tab;
    click(1, Qt::ControlModifier);
    EXPECT(first_tab->state().focused);
    EXPECT(capture.focus_events_for_target > 0);
    EXPECT_EQ(capture.target_focus_events_with_focused_state, capture.focus_events_for_target);
    EXPECT(capture.selection_events > 0);

    capture = {};
    capture.target_interface = second_tab;
    click(2, Qt::ShiftModifier);
    EXPECT(second_tab->state().focused);
    EXPECT(capture.focus_events_for_target > 0);
    EXPECT_EQ(capture.target_focus_events_with_focused_state, capture.focus_events_for_target);
    EXPECT(capture.selection_events > 0);

    capture = {};
    capture.target_interface = pinned_tab;
    auto prior_selection_event_count = capture.selection_events;
    click(3, Qt::ControlModifier);
    EXPECT(pinned_tab->state().focused);
    EXPECT(capture.focus_events_for_target > 0);
    EXPECT_EQ(capture.target_focus_events_with_focused_state, capture.focus_events_for_target);
    EXPECT_EQ(capture.selection_events, prior_selection_event_count);
    EXPECT_EQ(view.selected_tab_ids(), (Vector<SessionTabId> { 1, 2 }));

    s_accessible_update_capture = nullptr;
    QAccessible::installUpdateHandler(previous_handler);
}

TEST_CASE(multi_selection_uses_ordered_window_over_a_virtualized_three_thousand_tab_projection)
{
    TabModel model;
    Vector<TabModelRecord> records;
    records.ensure_capacity(3000);
    for (SessionTabId id = 1; id <= 3000; ++id)
        records.append({ .id = id, .window_id = 1, .url = strip_test_url() });
    MUST(model.insert_tabs(AK::move(records)));

    Ladybird::TabStripView view(model, 1);
    view.set_projection(Ladybird::TabStripView::Axis::Horizontal, {}, false);
    view.resize(600, 40);
    view.show();
    QApplication::processEvents();
    size_t activations = 0;
    view.set_on_activate([&](auto) { ++activations; });

    view.ensure_visible(ModelItemId::tab(3000));
    QApplication::processEvents();
    auto click_id = [&](SessionTabId id, Qt::KeyboardModifiers modifiers) {
        auto rect = view.item_rect_global(ModelItemId::tab(id));
        EXPECT(rect.has_value());
        if (!rect.has_value())
            return;
        auto local_rect = QRect(view.viewport()->mapFromGlobal(rect->topLeft()), rect->size());
        auto visible_rect = local_rect.intersected(view.viewport()->rect());
        EXPECT(!visible_rect.isEmpty());
        if (visible_rect.isEmpty())
            return;
        auto point = visible_rect.center();
        auto hit = view.item_at(point);
        EXPECT(hit.has_value());
        if (!hit.has_value())
            return;
        EXPECT_EQ(hit.value(), ModelItemId::tab(id));
        auto global = view.viewport()->mapToGlobal(point);
        QMouseEvent press(QEvent::MouseButtonPress, QPointF(point), QPointF(point), QPointF(global), Qt::LeftButton, Qt::LeftButton, modifiers);
        QApplication::sendEvent(view.viewport(), &press);
        QMouseEvent release(QEvent::MouseButtonRelease, QPointF(point), QPointF(point), QPointF(global), Qt::LeftButton, Qt::NoButton, modifiers);
        QApplication::sendEvent(view.viewport(), &release);
    };
    click_id(2998, Qt::ControlModifier);
    click_id(3000, Qt::ShiftModifier);

    EXPECT_EQ(view.projection_count(), 3000u);
    EXPECT_EQ(view.selected_tab_ids(), (Vector<SessionTabId> { 2998, 2999, 3000 }));
    EXPECT(view.last_painted_count() <= static_cast<size_t>(view.viewport()->width() / 16 + 2));
    EXPECT_EQ(activations, 0u);
}

TEST_CASE(ctrl_a_selects_all_three_thousand_siblings_without_rebuilding_projection)
{
    TabModel model;
    Vector<TabModelRecord> records;
    records.ensure_capacity(3000);
    for (SessionTabId id = 1; id <= 3000; ++id)
        records.append({ .id = id, .window_id = 1, .url = strip_test_url() });
    MUST(model.insert_tabs(AK::move(records)));

    Ladybird::TabStripView view(model, 1);
    view.set_projection(Ladybird::TabStripView::Axis::Horizontal, {}, false);
    view.resize(600, 40);
    view.show();
    QApplication::processEvents();
    size_t activations = 0;
    view.set_on_activate([&](auto) { ++activations; });
    view.set_selected(ModelItemId::tab(3000));
    auto revision_before = model.revision();
    auto rebuilds_before = view.projection_rebuild_count();

    QKeyEvent select_all(QEvent::KeyPress, Qt::Key_A, Qt::ControlModifier);
    QApplication::sendEvent(&view, &select_all);
    QApplication::processEvents();

    auto selected = view.selected_tab_ids();
    EXPECT_EQ(selected.size(), 3000u);
    if (selected.size() == 3000u) {
        EXPECT_EQ(selected[0], 1u);
        EXPECT_EQ(selected[2999], 3000u);
    }
    EXPECT_EQ(view.projection_count(), 3000u);
    EXPECT_EQ(view.projection_rebuild_count(), rebuilds_before);
    EXPECT(view.last_painted_count() < 32);
    EXPECT_EQ(model.revision(), revision_before);
    EXPECT_EQ(activations, 0u);
}


TEST_CASE(plain_leaf_click_callback_excludes_modifiers_drags_and_close_glyph)
{
    TabModel model;
    Vector<TabModelRecord> records;
    for (SessionTabId id = 1; id <= 3; ++id)
        records.append({ .id = id, .window_id = 1, .title = MUST(String::formatted("Tab {}", id)), .url = strip_test_url() });
    MUST(model.insert_tabs(move(records)));

    Ladybird::TabStripView view(model, 1);
    view.resize(600, 44);
    view.show();
    QApplication::processEvents();

    Vector<ModelItemId> activations;
    Vector<SessionTabId> plain_clicks;
    Optional<ModelItemId> close_requested;
    view.set_on_activate([&](auto item) { activations.append(item); });
    view.set_on_plain_leaf_clicked([&](auto id) { plain_clicks.append(id); });
    view.set_on_close_requested([&](auto item) { close_requested = item; });

    auto click = [&](QPoint point, Qt::KeyboardModifiers modifiers) {
        auto global = view.viewport()->mapToGlobal(point);
        QMouseEvent press(QEvent::MouseButtonPress, QPointF(point), QPointF(point), QPointF(global), Qt::LeftButton, Qt::LeftButton, modifiers);
        QApplication::sendEvent(view.viewport(), &press);
        QMouseEvent release(QEvent::MouseButtonRelease, QPointF(point), QPointF(point), QPointF(global), Qt::LeftButton, Qt::NoButton, modifiers);
        QApplication::sendEvent(view.viewport(), &release);
    };

    click({ 20, 18 }, Qt::NoModifier);
    EXPECT(activations.size() == 1 && activations[0] == ModelItemId::tab(1));
    EXPECT(plain_clicks.size() == 1 && plain_clicks[0] == 1);

    click({ 210, 18 }, Qt::ControlModifier);
    EXPECT(plain_clicks.size() == 1);

    auto cross_release_global = view.viewport()->mapToGlobal(QPoint(220, 18));
    QMouseEvent cross_press(QEvent::MouseButtonPress, QPointF(20, 18), QPointF(20, 18), QPointF(view.viewport()->mapToGlobal(QPoint(20, 18))), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(view.viewport(), &cross_press);
    QMouseEvent cross_release(QEvent::MouseButtonRelease, QPointF(220, 18), QPointF(220, 18), QPointF(cross_release_global), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(view.viewport(), &cross_release);
    EXPECT(plain_clicks.size() == 1);

    auto drag_start = QPoint(210, 18);
    auto drag_global = view.viewport()->mapToGlobal(drag_start);
    QMouseEvent drag_press(QEvent::MouseButtonPress, QPointF(drag_start), QPointF(drag_start), QPointF(drag_global), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(view.viewport(), &drag_press);
    auto drag_end = drag_start + QPoint(16, 0);
    QMouseEvent drag_move(QEvent::MouseMove, QPointF(drag_end), QPointF(drag_end), QPointF(view.viewport()->mapToGlobal(drag_end)), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(view.viewport(), &drag_move);
    QMouseEvent drag_release(QEvent::MouseButtonRelease, QPointF(drag_end), QPointF(drag_end), QPointF(view.viewport()->mapToGlobal(drag_end)), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(view.viewport(), &drag_release);
    EXPECT(plain_clicks.size() == 1);

    view.set_selected(ModelItemId::tab(3));
    auto tab_three_index = Ladybird::TabStripViewTestAccess::index_of(view, ModelItemId::tab(3));
    ASSERT(tab_three_index.has_value());
    auto close_rect = Ladybird::TabStripViewTestAccess::close_button_rect(view, tab_three_index.value());
    auto close_point = close_rect.center();
    click(close_point, Qt::NoModifier);
    EXPECT(close_requested.has_value() && close_requested.value() == ModelItemId::tab(3));
    EXPECT(plain_clicks.size() == 1);
}

TEST_CASE(hovering_distant_tabs_only_repaints_the_two_changed_cells)
{
    TabModel model;
    Vector<TabModelRecord> records;
    for (SessionTabId id = 1; id <= 3000; ++id)
        records.append({ .id = id, .window_id = 1, .url = strip_test_url() });
    MUST(model.insert_tabs(AK::move(records)));

    for (auto axis : { Ladybird::TabStripView::Axis::Horizontal, Ladybird::TabStripView::Axis::Vertical }) {
        Ladybird::TabStripView view(model, 1);
        view.set_projection(axis);
        view.resize(1200, axis == Ladybird::TabStripView::Axis::Vertical ? 600 : 42);
        size_t painted = 0;
        view.set_icon_provider([&](SessionTabId) {
            ++painted;
            return QIcon {};
        });
        view.show();
        QApplication::processEvents();
        auto visible = view.visible_range();
        VERIFY(visible.end > visible.first + 4);
        auto hover = [&](size_t index) {
            auto rect = view.item_rect_global(ModelItemId::tab(static_cast<SessionTabId>(index + 1)));
            VERIFY(rect.has_value());
            QPointF global(rect->center());
            QPointF local(view.viewport()->mapFromGlobal(global.toPoint()));
            QMouseEvent move(QEvent::MouseMove, local, local, global, Qt::NoButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(view.viewport(), &move);
            QApplication::processEvents();
        };
        hover(visible.first + 1);
        painted = 0;
        auto rebuilds = view.projection_rebuild_count();
        for (size_t i = 0; i < 20; ++i)
            hover(i % 2 == 0 ? visible.end - 2 : visible.first + 1);
        EXPECT_EQ(painted, 40u);
        EXPECT_EQ(view.projection_rebuild_count(), rebuilds);
    }
}

TEST_CASE(single_space_and_hidden_pinned_titles_use_compact_stable_widths)
{
    TabModel model;
    MUST(model.insert_tabs({
        { .id = 1, .window_id = 1, .title = "Ordinary title"_string, .url = strip_test_url(), .display_title_override = " "_string },
        { .id = 2, .window_id = 1, .title = "Pinned tab title"_string, .url = strip_test_url(), .pinned = true },
        { .id = 3, .window_id = 1, .title = "I"_string, .url = strip_test_url() },
    }));
    Ladybird::TabStripView view(model, 1);
    view.resize(800, 42);
    view.show();
    QApplication::processEvents();
    auto blank = ModelItemId::tab(1);
    auto pinned = ModelItemId::tab(2);
    auto short_tab = ModelItemId::tab(3);
    auto blank_width = view.item_rect_global(blank).value().width();
    EXPECT(blank_width < 72);
    auto pinned_width = view.item_rect_global(pinned).value().width();
    EXPECT(pinned_width >= 72);
    EXPECT(view.item_rect_global(short_tab).value().width() < 72);
    view.set_selected(blank);
    EXPECT_EQ(view.item_rect_global(blank).value().width(), blank_width);
    auto options = view.presentation_options();
    options.hide_pinned_tab_titles = true;
    view.set_presentation_options(options);
    EXPECT(view.item_rect_global(pinned).value().width() < pinned_width);
    EXPECT_EQ(model.tab(2)->title, "Pinned tab title"_string);
}
