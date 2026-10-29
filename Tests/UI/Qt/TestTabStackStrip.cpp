/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <LibWebView/TabModel.h>
#include <UI/Qt/TabStackStrip.h>
#include <UI/Qt/TabStripView.h>

#include <QApplication>
#include <QImage>
#include <QMouseEvent>
#include <QSizePolicy>
#include <QThread>
#include <QToolButton>

using namespace WebView;

static URL::URL stack_strip_url()
{
    auto parsed = URL::Parser::basic_parse("https://stack-strip.test/"sv);
    VERIFY(parsed.has_value());
    return parsed.release_value();
}

static void click_item(Ladybird::TabStripView& view, QPoint position)
{
    auto global_position = view.viewport()->mapToGlobal(position);
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(position), QPointF(position), QPointF(global_position), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(view.viewport(), &press);
    QMouseEvent release(QEvent::MouseButtonRelease, QPointF(position), QPointF(position), QPointF(global_position), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(view.viewport(), &release);
}

static void right_click_item(Ladybird::TabStripView& view, QPoint position)
{
    auto global_position = view.viewport()->mapToGlobal(position);
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(position), QPointF(position), QPointF(global_position), Qt::RightButton, Qt::RightButton, Qt::NoModifier);
    QApplication::sendEvent(view.viewport(), &press);
    QMouseEvent release(QEvent::MouseButtonRelease, QPointF(position), QPointF(position), QPointF(global_position), Qt::RightButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(view.viewport(), &release);
}

static void drag_item_to(Ladybird::TabStripView& source_view, QPoint source_position, QPoint target_global_position, bool wait_for_group_dwell = false)
{
    auto source_global_position = source_view.viewport()->mapToGlobal(source_position);
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(source_position), QPointF(source_position), QPointF(source_global_position), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(source_view.viewport(), &press);

    auto target_local_position = source_view.viewport()->mapFromGlobal(target_global_position);
    QMouseEvent move(QEvent::MouseMove, QPointF(target_local_position), QPointF(target_local_position), QPointF(target_global_position), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(source_view.viewport(), &move);
    if (wait_for_group_dwell) {
        QThread::msleep(460);
        QMouseEvent hover(QEvent::MouseMove, QPointF(target_local_position), QPointF(target_local_position), QPointF(target_global_position), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(source_view.viewport(), &hover);
    }

    QMouseEvent release(QEvent::MouseButtonRelease, QPointF(target_local_position), QPointF(target_local_position), QPointF(target_global_position), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(source_view.viewport(), &release);
}

static Optional<QPoint> position_of_item(Ladybird::TabStripView& view, ModelItemId item)
{
    auto y = view.viewport()->height() / 2;
    for (int x = 0; x < view.viewport()->width(); x += 4) {
        if (view.item_at({ x, y }) == item)
            return QPoint { x, y };
    }
    return {};
}

TEST_CASE(horizontal_stack_strip_virtualizes_large_secondary_row)
{
    TabModel model;
    MUST(model.create_stack({ .id = { 10 }, .window_id = 1, .name = "Large group"_string }));
    Vector<TabModelRecord> tabs;
    tabs.ensure_capacity(3000);
    for (i64 id = 1; id <= 3000; ++id)
        tabs.append({ .id = id, .window_id = 1, .parent_stack = StackId { 10 }, .title = "Large child"_string, .url = stack_strip_url() });
    MUST(model.insert_tabs(move(tabs)));

    Ladybird::TabStackStrip strip(model, 1);
    strip.resize(480, 180);
    strip.show();
    QApplication::processEvents();
    strip.set_current_tab(1);
    QApplication::processEvents();

    EXPECT_EQ(strip.mode(), Ladybird::TabStackStrip::Mode::Horizontal);
    EXPECT_EQ(strip.primary_strip().maximumHeight(), 36);
    EXPECT_EQ(strip.secondary_strip().maximumHeight(), 36);
    EXPECT_EQ(strip.primary_strip().projection_count(), 1u);
    EXPECT_EQ(strip.secondary_strip().projection_count(), 3000u);
    EXPECT(&strip.primary_strip() != &strip.secondary_strip());
    auto range = strip.secondary_strip().visible_range();
    EXPECT(range.end > range.first);
    EXPECT(strip.secondary_strip().last_painted_count() <= range.end - range.first);
    EXPECT(strip.breadcrumb_path() == (Vector<StackId> { StackId { 10 } }));

    strip.set_mode(Ladybird::TabStackStrip::Mode::Vertical);
    EXPECT_EQ(strip.primary_strip().projection_count(), 3001u);
    EXPECT_EQ(strip.secondary_strip().isVisible(), false);
    EXPECT_EQ(strip.primary_strip().sizePolicy().verticalPolicy(), QSizePolicy::Expanding);
    strip.set_mode(Ladybird::TabStackStrip::Mode::Horizontal);
    EXPECT_EQ(strip.secondary_strip().projection_count(), 3000u);

    strip.set_current_tab(1);
    auto& secondary = strip.secondary_strip();
    auto source_position = position_of_item(secondary, ModelItemId::tab(1));
    auto target_position = position_of_item(secondary, ModelItemId::tab(3));
    ASSERT(source_position.has_value());
    ASSERT(target_position.has_value());
    Optional<TabModelDelta> reorder_delta;
    size_t activations = 0;
    strip.set_on_activate([&](auto) { ++activations; });
    model.set_change_callback([&](auto const& delta) { reorder_delta = delta; });
    strip.set_on_drop_requested([&](auto const& intent) {
        EXPECT_EQ(intent.kind, Ladybird::TabStackDragIntent::DropKind::Reorder);
        EXPECT_EQ(intent.source, ModelItemId::tab(1));
        EXPECT_EQ(intent.target, ModelItemId::tab(3));
        MUST(model.reorder(intent.source, 1));
        if (reorder_delta.has_value())
            strip.refresh(reorder_delta.value());
    });
    auto target_global = secondary.viewport()->mapToGlobal(target_position.value() + QPoint { 32, 0 });
    drag_item_to(secondary, source_position.value(), target_global);
    EXPECT(model.children(1, StackId { 10 })[0] == ModelItemId::tab(2));
    EXPECT(model.children(1, StackId { 10 })[1] == ModelItemId::tab(1));
    EXPECT(model.children(1, StackId { 10 })[2] == ModelItemId::tab(3));
    EXPECT_EQ(activations, 0u);
    EXPECT_EQ(secondary.projection_count(), 3000u);
    QImage image(secondary.viewport()->size(), QImage::Format_ARGB32);
    secondary.viewport()->render(&image);
    EXPECT(secondary.last_painted_count() <= secondary.visible_range().end - secondary.visible_range().first + 4);
}

TEST_CASE(dwell_groups_a_tab_into_a_nested_stack_across_strip_rows)
{
    TabModel model;
    MUST(model.create_stack({ .id = { 10 }, .window_id = 1, .name = "Outer"_string }));
    MUST(model.create_stack({ .id = { 11 }, .window_id = 1, .parent_stack = StackId { 10 }, .name = "Nested target"_string }));
    MUST(model.insert_tabs({
        { .id = 2, .window_id = 1, .parent_stack = StackId { 11 }, .url = stack_strip_url() },
        { .id = 20, .window_id = 1, .parent_stack = StackId { 10 }, .url = stack_strip_url() },
    }));
    Ladybird::TabStackStrip strip(model, 1);
    strip.resize(600, 180);
    strip.show();
    QApplication::processEvents();
    strip.set_current_tab(20);
    auto& secondary = strip.secondary_strip();
    auto source_position = position_of_item(secondary, ModelItemId::tab(20));
    auto target_position = position_of_item(secondary, ModelItemId::stack({ 11 }));
    ASSERT(source_position.has_value());
    ASSERT(target_position.has_value());

    Optional<Ladybird::TabStackDragIntent::DropIntent> received_intent;
    strip.set_on_drop_requested([&](auto const& intent) {
        received_intent = intent;
        auto children = model.children(1, StackId { 11 });
        MUST(model.move_items({ intent.source }, 1, StackId { 11 }, children.size()));
    });

    auto source_global = secondary.viewport()->mapToGlobal(source_position.value());
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(source_position.value()), QPointF(source_position.value()), QPointF(source_global), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(secondary.viewport(), &press);
    auto target_global = secondary.viewport()->mapToGlobal(target_position.value() + QPoint { 40, 0 });
    auto target_local = secondary.viewport()->mapFromGlobal(target_global);
    QMouseEvent move(QEvent::MouseMove, QPointF(target_local), QPointF(target_local), QPointF(target_global), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(secondary.viewport(), &move);
    QThread::msleep(460);
    QMouseEvent dwell(QEvent::MouseMove, QPointF(target_local), QPointF(target_local), QPointF(target_global), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(secondary.viewport(), &dwell);
    EXPECT(secondary.drag_feedback_item() == Optional<ModelItemId> { ModelItemId::stack({ 11 }) });
    EXPECT(secondary.drag_feedback() == Optional<Ladybird::TabStripView::DragFeedback> { Ladybird::TabStripView::DragFeedback::Group });
    QMouseEvent release(QEvent::MouseButtonRelease, QPointF(target_local), QPointF(target_local), QPointF(target_global), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(secondary.viewport(), &release);

    ASSERT(received_intent.has_value());
    EXPECT_EQ(received_intent->kind, Ladybird::TabStackDragIntent::DropKind::Group);
    EXPECT_EQ(received_intent->target, ModelItemId::stack({ 11 }));
    EXPECT(model.tab(20)->parent_stack == Optional<StackId> { StackId { 11 } });
}

TEST_CASE(disappearing_drag_target_cancels_before_drop_callback)
{
    TabModel model;
    MUST(model.insert_tabs({
        { .id = 1, .window_id = 1, .url = stack_strip_url() },
        { .id = 2, .window_id = 1, .url = stack_strip_url() },
    }));
    Ladybird::TabStackStrip strip(model, 1);
    strip.resize(600, 120);
    strip.show();
    QApplication::processEvents();
    auto& primary = strip.primary_strip();
    auto source_position = position_of_item(primary, ModelItemId::tab(1));
    auto target_position = position_of_item(primary, ModelItemId::tab(2));
    ASSERT(source_position.has_value());
    ASSERT(target_position.has_value());
    size_t drop_count = 0;
    strip.set_on_drop_requested([&](auto const&) { ++drop_count; });

    auto source_global = primary.viewport()->mapToGlobal(source_position.value());
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(source_position.value()), QPointF(source_position.value()), QPointF(source_global), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(primary.viewport(), &press);
    auto target_global = primary.viewport()->mapToGlobal(target_position.value() + QPoint { 50, 0 });
    auto target_local = primary.viewport()->mapFromGlobal(target_global);
    QMouseEvent move(QEvent::MouseMove, QPointF(target_local), QPointF(target_local), QPointF(target_global), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(primary.viewport(), &move);

    auto closed = model.close_snapshot({ 2 });
    ASSERT(!closed.is_error());
    TabModelDelta removed;
    removed.removed.append(ModelItemId::tab(2));
    strip.refresh(removed);
    QMouseEvent release(QEvent::MouseButtonRelease, QPointF(target_local), QPointF(target_local), QPointF(target_global), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(primary.viewport(), &release);

    EXPECT_EQ(drop_count, 0u);
    EXPECT(!primary.drag_feedback_item().has_value());
}

TEST_CASE(lost_grab_deactivation_and_replacement_press_cancel_shared_drag_state)
{
    TabModel model;
    MUST(model.create_stack({ .id = { 10 }, .window_id = 1, .name = "Group"_string }));
    MUST(model.insert_tabs({
        { .id = 1, .window_id = 1, .parent_stack = StackId { 10 }, .url = stack_strip_url() },
        { .id = 2, .window_id = 1, .parent_stack = StackId { 10 }, .url = stack_strip_url() },
    }));
    Ladybird::TabStackStrip strip(model, 1);
    strip.resize(480, 120);
    strip.show();
    QApplication::processEvents();
    strip.set_current_tab(1);

    auto& view = strip.secondary_strip();
    auto source_position = position_of_item(view, ModelItemId::tab(1));
    auto target_position = position_of_item(view, ModelItemId::tab(2));
    ASSERT(source_position.has_value());
    ASSERT(target_position.has_value());
    size_t drop_count = 0;
    strip.set_on_drop_requested([&](auto const&) { ++drop_count; });

    auto begin_drag_to_target = [&] {
        auto source_global = view.viewport()->mapToGlobal(source_position.value());
        QMouseEvent press(QEvent::MouseButtonPress, QPointF(source_position.value()), QPointF(source_position.value()), QPointF(source_global), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(view.viewport(), &press);
        auto target_global = view.viewport()->mapToGlobal(target_position.value() + QPoint { 48, 0 });
        auto target_local = view.viewport()->mapFromGlobal(target_global);
        QMouseEvent move(QEvent::MouseMove, QPointF(target_local), QPointF(target_local), QPointF(target_global), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(view.viewport(), &move);
    };

    begin_drag_to_target();
    EXPECT(view.drag_feedback_item() == Optional<ModelItemId> { ModelItemId::tab(2) });
    QEvent ungrab(QEvent::UngrabMouse);
    QApplication::sendEvent(view.viewport(), &ungrab);
    EXPECT(!view.drag_feedback_item().has_value());
    auto target_global = view.viewport()->mapToGlobal(target_position.value());
    QMouseEvent late_release(QEvent::MouseButtonRelease, QPointF(target_position.value()), QPointF(target_position.value()), QPointF(target_global), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(view.viewport(), &late_release);
    EXPECT_EQ(drop_count, 0u);

    begin_drag_to_target();
    EXPECT(view.drag_feedback_item() == Optional<ModelItemId> { ModelItemId::tab(2) });
    QEvent deactivation(QEvent::WindowDeactivate);
    QApplication::sendEvent(&view, &deactivation);
    EXPECT(!view.drag_feedback_item().has_value());

    begin_drag_to_target();
    EXPECT(view.drag_feedback_item() == Optional<ModelItemId> { ModelItemId::tab(2) });
    auto replacement_global = view.viewport()->mapToGlobal(target_position.value());
    QMouseEvent replacement_press(QEvent::MouseButtonPress, QPointF(target_position.value()), QPointF(target_position.value()), QPointF(replacement_global), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(view.viewport(), &replacement_press);
    EXPECT(!view.drag_feedback_item().has_value());
    EXPECT_EQ(drop_count, 0u);
}

TEST_CASE(nested_path_and_header_activation_nominate_at_most_one_valid_leaf)
{
    TabModel model;
    MUST(model.create_stack({ .id = { 10 }, .window_id = 1, .name = "Outer"_string }));
    MUST(model.create_stack({ .id = { 11 }, .window_id = 1, .parent_stack = StackId { 10 }, .name = "Inner"_string }));
    MUST(model.insert_tabs({
        { .id = 20, .window_id = 1, .parent_stack = StackId { 11 }, .url = stack_strip_url() },
        { .id = 21, .window_id = 1, .parent_stack = StackId { 11 }, .url = stack_strip_url() },
    }));
    MUST(model.activate_tab(21));

    Ladybird::TabStackStrip strip(model, 1);
    strip.resize(420, 180);
    strip.show();
    QApplication::processEvents();
    Vector<SessionTabId> activations;
    strip.set_on_activate([&](auto id) { activations.append(id); });
    strip.set_current_tab(20);
    EXPECT(strip.shown_stack() == Optional<StackId> { StackId { 11 } });
    EXPECT(strip.breadcrumb_path() == (Vector<StackId> { StackId { 10 }, StackId { 11 } }));
    EXPECT(strip.primary_strip().selected() == Optional<ModelItemId> { ModelItemId::stack({ 10 }) });
    EXPECT(strip.secondary_strip().selected() == Optional<ModelItemId> { ModelItemId::tab(20) });
    EXPECT(activations.is_empty());
    auto breadcrumbs = strip.findChildren<QToolButton*>(QString {}, Qt::FindDirectChildrenOnly);
    EXPECT_EQ(breadcrumbs.size(), 3);

    strip.set_current_tab(999);
    EXPECT(!strip.current_tab().has_value());
    EXPECT(!strip.shown_stack().has_value());
    for (auto* button : breadcrumbs)
        EXPECT(!button->isVisible());
    EXPECT(activations.is_empty());

    auto root_hit = strip.primary_strip().item_at(QPoint(40, strip.primary_strip().viewport()->height() / 2));
    EXPECT(root_hit == Optional<ModelItemId> { ModelItemId::stack({ 10 }) });
    click_item(strip.primary_strip(), QPoint(40, strip.primary_strip().viewport()->height() / 2));
    EXPECT(strip.shown_stack() == Optional<StackId> { StackId { 10 } });
    EXPECT_EQ(activations.size(), 1u);
    EXPECT_EQ(activations[0], 21);

    auto nested_hit = strip.secondary_strip().item_at(QPoint(40, strip.secondary_strip().viewport()->height() / 2));
    EXPECT(nested_hit == Optional<ModelItemId> { ModelItemId::stack({ 11 }) });
    click_item(strip.secondary_strip(), QPoint(40, strip.secondary_strip().viewport()->height() / 2));
    EXPECT(strip.shown_stack() == Optional<StackId> { StackId { 11 } });
    EXPECT_EQ(activations.size(), 2u);
    EXPECT_EQ(activations[1], 21);

    strip.set_mode(Ladybird::TabStackStrip::Mode::Vertical);
    strip.refresh({});
    EXPECT_EQ(activations.size(), 2u);
}

TEST_CASE(empty_stack_navigation_and_refresh_repair_do_not_activate)
{
    TabModel model;
    MUST(model.create_stack({ .id = { 29 }, .window_id = 1, .name = "Empty"_string }));
    MUST(model.create_stack({ .id = { 30 }, .window_id = 1, .name = "Outer"_string }));
    MUST(model.create_stack({ .id = { 31 }, .window_id = 1, .parent_stack = StackId { 30 }, .name = "Nested empty"_string }));
    MUST(model.insert_tab({ .id = 40, .window_id = 1, .parent_stack = StackId { 31 }, .url = stack_strip_url() }));
    Ladybird::TabStackStrip strip(model, 1);
    strip.resize(420, 180);
    strip.show();
    QApplication::processEvents();
    Vector<SessionTabId> activations;
    strip.set_on_activate([&](auto id) { activations.append(id); });

    auto empty_position = position_of_item(strip.primary_strip(), ModelItemId::stack({ 29 }));
    ASSERT(empty_position.has_value());
    click_item(strip.primary_strip(), empty_position.value());
    EXPECT(strip.shown_stack() == Optional<StackId> { StackId { 29 } });
    EXPECT(activations.is_empty());

    strip.set_current_tab(40);
    Optional<TabModelDelta> latest_delta;
    model.set_change_callback([&](auto const& delta) { latest_delta = delta; });
    MUST(model.move_items({ ModelItemId::tab(40) }, 2, {}, 0));
    ASSERT(latest_delta.has_value());
    strip.refresh(latest_delta.value());
    EXPECT(!strip.current_tab().has_value());
    EXPECT(strip.shown_stack() == Optional<StackId> { StackId { 31 } });
    EXPECT(activations.is_empty());

    latest_delta.clear();
    MUST(model.move_items({ ModelItemId::stack({ 30 }) }, 2, {}, 1));
    ASSERT(latest_delta.has_value());
    strip.refresh(latest_delta.value());
    EXPECT(!strip.shown_stack().has_value());
    EXPECT_EQ(strip.breadcrumb_control_count(), 0u);
    EXPECT(activations.is_empty());
}

TEST_CASE(stack_context_menu_reaches_empty_header_without_activation)
{
    TabModel model;
    MUST(model.create_stack({ .id = { 71 }, .window_id = 1, .name = "Empty destination"_string }));
    Ladybird::TabStackStrip strip(model, 1);
    strip.resize(420, 120);
    strip.show();
    QApplication::processEvents();

    Optional<ModelItemId> context_item;
    Vector<SessionTabId> activations;
    strip.set_on_context_requested([&](auto item, auto) { context_item = item; });
    strip.set_on_activate([&](auto id) { activations.append(id); });
    auto point = position_of_item(strip.primary_strip(), ModelItemId::stack({ 71 }));
    ASSERT(point.has_value());
    right_click_item(strip.primary_strip(), point.value());

    EXPECT(context_item == Optional<ModelItemId> { ModelItemId::stack({ 71 }) });
    EXPECT(activations.is_empty());
    EXPECT_EQ(model.stack({ 71 })->descendant_count, 0u);
}

TEST_CASE(breadcrumb_controls_cover_maximum_model_stack_depth)
{
    TabModel model;
    Vector<Variant<TabModelStack, TabModelRecord>> tree;
    Optional<StackId> parent;
    for (i64 id = 100; id < 165; ++id) {
        tree.append(TabModelStack { .id = { id }, .window_id = 1, .parent_stack = parent });
        parent = StackId { id };
    }
    MUST(model.insert_tree(move(tree)));

    Ladybird::TabStackStrip strip(model, 1);
    strip.resize(420, 180);
    strip.show();
    QApplication::processEvents();
    for (i64 id = 100; id < 165; ++id) {
        auto target = ModelItemId::stack({ id });
        auto* view = id == 100 ? &strip.primary_strip() : &strip.secondary_strip();
        auto position = position_of_item(*view, target);
        ASSERT(position.has_value());
        click_item(*view, position.value());
        EXPECT(strip.shown_stack() == Optional<StackId> { StackId { id } });
    }
    EXPECT_EQ(strip.breadcrumb_path().size(), 65u);
    EXPECT_EQ(strip.breadcrumb_control_count(), 66u);
    EXPECT_EQ(strip.secondary_strip().projection_count(), 0u);
}
