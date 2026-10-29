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
#include <QMouseEvent>
#include <QSizePolicy>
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
    QMouseEvent event(QEvent::MouseButtonPress, QPointF(position), QPointF(position), QPointF(global_position), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(view.viewport(), &event);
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
