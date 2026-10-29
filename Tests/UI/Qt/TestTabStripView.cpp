/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/StdLibExtras.h>
#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <LibWebView/TabModel.h>
#include <UI/Qt/TabStripView.h>

#include <QAccessible>
#include <QAccessibleActionInterface>
#include <QApplication>
#include <QImage>
#include <QKeyEvent>
#include <QScrollBar>
#include <QWheelEvent>

#include <memory>

using namespace WebView;

static URL::URL strip_test_url()
{
    auto parsed = URL::Parser::basic_parse("https://example.test/"sv);
    VERIFY(parsed.has_value());
    return parsed.release_value();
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

    EXPECT_EQ(view.projection_count(), 1u);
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
    EXPECT_EQ(view.projection_count(), 1u);
    EXPECT_EQ(view.projection_rebuild_count(), rebuilds + 1);
    EXPECT(view.selected().has_value() && *view.selected() == ModelItemId::tab(3000));
    EXPECT(view.focus_id().has_value() && *view.focus_id() == ModelItemId::stack({ 50 }));
}

TEST_CASE(root_stack_collapse_and_horizontal_wheel)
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
    EXPECT_EQ(view.projection_count(), 0u);

    MUST(model.set_collapsed({ 90 }, false));
    TabModelDelta root_expanded;
    root_expanded.updated.append(ModelItemId::stack({ 90 }));
    view.refresh(root_expanded);
    EXPECT_EQ(view.projection_count(), 21u);

    view.set_projection(Ladybird::TabStripView::Axis::Horizontal);
    EXPECT_EQ(view.projection_count(), 21u);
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

    Optional<ModelItemId> toggled;
    view->set_on_stack_toggle_requested([&](auto id) { toggled = id; });
    auto* stack_actions = stack_accessible->actionInterface();
    ASSERT(stack_actions);
    stack_actions->doAction(QAccessibleActionInterface::toggleAction());
    EXPECT(toggled.has_value() && *toggled == ModelItemId::stack({ 150 }));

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
    EXPECT_EQ(stack_accessible->childCount(), 0);
    EXPECT(stack_accessible->state().collapsed);
    EXPECT(!QAccessible::accessibleInterface(first_id));

    MUST(model.set_collapsed({ 150 }, false));
    TabModelDelta expanded;
    expanded.updated.append(ModelItemId::stack({ 150 }));
    view->refresh(expanded);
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
    Optional<ModelItemId> toggled;
    view.set_on_activate([&](auto id) { activated.append(id); });
    view.set_on_close_requested([&](auto id) { closed = id; });
    view.set_on_context_requested([&](auto id, auto) { context_requested = id; });
    view.set_on_stack_toggle_requested([&](auto id) { toggled = id; });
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
    QMouseEvent disclosure(QEvent::MouseButtonPress, QPointF(8, 10), QPointF(8, 10), QPointF(8, 10), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(view.viewport(), &disclosure);
    EXPECT(toggled.has_value() && *toggled == ModelItemId::stack({ 80 }));
}
