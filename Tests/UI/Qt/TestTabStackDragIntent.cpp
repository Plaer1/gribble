/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibTest/TestCase.h>
#include <UI/Qt/TabStackDragIntent.h>
#include <cmath>
#include <limits>

using namespace Ladybird;
using WebView::ModelItemId;
using WebView::SessionWindowId;

static constexpr TabStackDragIntent::Point point { 20, 20 };
static constexpr TabStackDragIntent::Rect target_rect { 0, 0, 100, 40 };

TEST_CASE(short_hover_drops_as_reorder_and_dwell_boundary_groups)
{
    TabStackDragIntent immediate;
    EXPECT(!immediate.begin(ModelItemId::tab(1), 10, point, 100).is_error());
    EXPECT(!immediate.update_hover(ModelItemId::tab(2), 10, target_rect, point, 100).is_error());
    auto immediate_drop = immediate.drop(point, 549).release_value();
    EXPECT(immediate_drop.has_value());
    EXPECT_EQ(immediate_drop->kind, TabStackDragIntent::DropKind::Reorder);
    EXPECT_EQ(immediate_drop->side, TabStackDragIntent::Side::Before);
    EXPECT_EQ(immediate_drop->source, ModelItemId::tab(1));
    EXPECT_EQ(immediate_drop->target, ModelItemId::tab(2));

    TabStackDragIntent deliberate;
    EXPECT(!deliberate.begin(ModelItemId::tab(3), 10, point, 100).is_error());
    EXPECT(!deliberate.update_hover(ModelItemId::stack({ 8 }), 10, target_rect, point, 100).is_error());
    EXPECT(!deliberate.advance(point, 549).release_value().has_value());
    auto ready = deliberate.advance(point, 550).release_value();
    EXPECT(ready.has_value());
    EXPECT_EQ(ready->source, ModelItemId::tab(3));
    EXPECT_EQ(ready->target, ModelItemId::stack({ 8 }));
    EXPECT(!deliberate.advance(point, 551).release_value().has_value());
    auto grouped = deliberate.drop(point, 551).release_value();
    EXPECT(grouped.has_value());
    EXPECT_EQ(grouped->kind, TabStackDragIntent::DropKind::Group);
}

TEST_CASE(group_progress_reports_pending_readiness_and_can_be_disabled)
{
    TabStackDragIntent::Config config;
    config.group_dwell_ms = 1000;
    TabStackDragIntent drag(config);
    EXPECT(!drag.begin(ModelItemId::tab(1), 10, point, 100).is_error());
    EXPECT(!drag.update_hover(ModelItemId::stack({ 5 }), 10, target_rect, point, 100).is_error());
    EXPECT_EQ(drag.group_progress(100), 0.0);
    EXPECT_EQ(drag.group_progress(600), 0.5);
    EXPECT_EQ(drag.group_progress(1100), 1.0);
    EXPECT(drag.advance(point, 1100).release_value().has_value());
    EXPECT_EQ(drag.group_progress(1100), 1.0);

    config.grouping_enabled = false;
    TabStackDragIntent reorder_only(config);
    EXPECT(!reorder_only.begin(ModelItemId::tab(2), 10, point, 2000).is_error());
    EXPECT(!reorder_only.update_hover(ModelItemId::tab(3), 10, target_rect, point, 2000).is_error());
    EXPECT_EQ(reorder_only.group_progress(4000), 0.0);
    auto dropped = reorder_only.drop(point, 4000).release_value();
    ASSERT(dropped.has_value());
    EXPECT_EQ(dropped->kind, TabStackDragIntent::DropKind::Reorder);
}

TEST_CASE(target_and_pointer_changes_restart_dwell)
{
    TabStackDragIntent drag;
    EXPECT(!drag.begin(ModelItemId::tab(1), 10, point, 100).is_error());
    EXPECT(!drag.update_hover(ModelItemId::stack({ 5 }), 10, target_rect, point, 100).is_error());

    auto other_target = TabStackDragIntent::Rect { 100, 0, 100, 40 };
    auto other_point = TabStackDragIntent::Point { 120, 20 };
    EXPECT(!drag.update_hover(ModelItemId::stack({ 6 }), 10, other_target, other_point, 400).release_value().has_value());
    EXPECT(!drag.advance(other_point, 849).release_value().has_value());
    EXPECT(drag.advance(other_point, 850).release_value().has_value());

    TabStackDragIntent moving;
    EXPECT(!moving.begin(ModelItemId::tab(2), 10, point, 1000).is_error());
    EXPECT(!moving.update_hover(ModelItemId::tab(3), 10, target_rect, point, 1000).is_error());
    auto moved_within_target = TabStackDragIntent::Point { 30, 20 };
    EXPECT(!moving.advance(moved_within_target, 1200).release_value().has_value());
    EXPECT(!moving.advance(moved_within_target, 1649).release_value().has_value());
    EXPECT(moving.advance(moved_within_target, 1650).release_value().has_value());

    EXPECT(!moving.update_hover({}, 0, {}, { 200, 200 }, 1700).is_error());
    EXPECT(!moving.drop({ 200, 200 }, 1701).release_value().has_value());
    EXPECT(!moving.is_dragging());
}

TEST_CASE(cancel_backwards_clock_and_invalid_geometry_clear_intent)
{
    TabStackDragIntent drag;
    EXPECT(!drag.begin(ModelItemId::tab(1), 10, point, 50).is_error());
    EXPECT(!drag.update_hover(ModelItemId::tab(2), 10, target_rect, point, 50).is_error());
    EXPECT(drag.advance(point, 49).is_error());
    EXPECT(!drag.is_dragging());

    EXPECT(!drag.begin(ModelItemId::tab(1), 10, point, 60).is_error());
    auto invalid_rect = TabStackDragIntent::Rect { 0, 0, std::numeric_limits<double>::infinity(), 40 };
    EXPECT(drag.update_hover(ModelItemId::stack({ 3 }), 10, invalid_rect, point, 61).is_error());
    EXPECT(!drag.drop(point, 62).release_value().has_value());

    EXPECT(!drag.begin(ModelItemId::tab(1), 10, point, 70).is_error());
    drag.cancel();
    EXPECT(!drag.is_dragging());
    EXPECT(drag.drop(point, 71).is_error());
}

TEST_CASE(invalid_ids_and_self_target_are_rejected_without_an_intent)
{
    TabStackDragIntent drag;
    EXPECT(drag.begin(ModelItemId::tab(0), 10, point, 0).is_error());
    EXPECT(drag.begin({ static_cast<ModelItemId::Kind>(99), 4 }, 10, point, 0).is_error());
    EXPECT(!drag.begin(ModelItemId::stack({ 9 }), 10, point, 1).is_error());
    EXPECT(drag.update_hover(ModelItemId::stack({ 9 }), 10, target_rect, point, 2).is_error());
    EXPECT(!drag.drop(point, 3).release_value().has_value());
    EXPECT(drag.begin(ModelItemId::tab(1), 0, point, 4).is_error());
}

TEST_CASE(nested_stack_and_cross_window_intents_preserve_stable_identity)
{
    TabStackDragIntent::Config config;
    config.axis = TabStackDragIntent::Axis::Vertical;
    TabStackDragIntent drag(config);
    auto start = TabStackDragIntent::Point { 50, 25 };
    auto target = TabStackDragIntent::Rect { 0, 0, 100, 100 };
    EXPECT(!drag.begin(ModelItemId::stack({ 101 }), 20, start, 100).is_error());
    EXPECT(!drag.update_hover(ModelItemId::stack({ 202 }), 21, target, start, 100).is_error());
    auto drop = drag.drop(start, 550).release_value();
    EXPECT(drop.has_value());
    EXPECT_EQ(drop->kind, TabStackDragIntent::DropKind::Group);
    EXPECT_EQ(drop->source, ModelItemId::stack({ 101 }));
    EXPECT_EQ(drop->target, ModelItemId::stack({ 202 }));
    EXPECT_EQ(drop->source_window, static_cast<SessionWindowId>(20));
    EXPECT_EQ(drop->target_window, static_cast<SessionWindowId>(21));
    EXPECT_EQ(drop->side, TabStackDragIntent::Side::Before);
}
