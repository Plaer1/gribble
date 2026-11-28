/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <UI/Qt/TabStackDragIntent.h>
#include <cmath>

namespace Ladybird {

TabStackDragIntent::TabStackDragIntent()
    : TabStackDragIntent(Config {})
{
}

TabStackDragIntent::TabStackDragIntent(Config config)
    : m_config(config)
{
    m_configuration_valid = m_config.group_dwell_ms > 0
        && std::isfinite(m_config.hover_slop)
        && m_config.hover_slop >= 0;
    switch (m_config.axis) {
    case Axis::Horizontal:
    case Axis::Vertical:
        break;
    default:
        m_configuration_valid = false;
        break;
    }
}

bool TabStackDragIntent::valid_item_id(WebView::ModelItemId id)
{
    if (id.value <= 0)
        return false;
    switch (id.kind) {
    case WebView::ModelItemId::Kind::Tab:
    case WebView::ModelItemId::Kind::Stack:
        return true;
    }
    return false;
}

bool TabStackDragIntent::valid_point(Point point)
{
    return std::isfinite(point.x) && std::isfinite(point.y);
}

bool TabStackDragIntent::valid_rect(Rect rect)
{
    return std::isfinite(rect.x) && std::isfinite(rect.y)
        && std::isfinite(rect.width) && std::isfinite(rect.height)
        && rect.width > 0 && rect.height > 0
        && std::isfinite(rect.x + rect.width) && std::isfinite(rect.y + rect.height);
}

bool TabStackDragIntent::contains(Rect rect, Point point) const
{
    return point.x >= rect.x && point.x < rect.x + rect.width
        && point.y >= rect.y && point.y < rect.y + rect.height;
}

bool TabStackDragIntent::is_in_group_zone(Rect rect, Point point) const
{
    auto coordinate = m_config.axis == Axis::Horizontal ? point.x : point.y;
    auto start = m_config.axis == Axis::Horizontal ? rect.x : rect.y;
    auto extent = m_config.axis == Axis::Horizontal ? rect.width : rect.height;
    return coordinate >= start + extent / 3.0 && coordinate < start + (2.0 * extent) / 3.0;
}

bool TabStackDragIntent::timestamp_is_valid(u64 now_ms)
{
    if (now_ms < m_last_timestamp_ms) {
        cancel();
        return false;
    }
    m_last_timestamp_ms = now_ms;
    return true;
}

void TabStackDragIntent::reset_hover()
{
    m_target.clear();
    m_target_window = 0;
    m_target_rect.clear();
    m_hover_started_at_ms = 0;
    m_group_ready_emitted = false;
    m_group_hovering = false;
    m_append_target = false;
    m_append_parent.clear();
    m_append_index = 0;
}

void TabStackDragIntent::restart_hover(WebView::ModelItemId target, WebView::SessionWindowId target_window, Rect rect, Point point, u64 now_ms)
{
    m_target = target;
    m_target_window = target_window;
    m_target_rect = rect;
    m_hover_anchor = point;
    m_hover_started_at_ms = now_ms;
    m_group_ready_emitted = false;
    m_group_hovering = is_in_group_zone(rect, point);
    m_append_target = false;
    m_append_parent.clear();
}

Optional<TabStackDragIntent::GroupReady> TabStackDragIntent::maybe_group_ready(u64 now_ms)
{
    if (!m_config.grouping_enabled)
        return {};
    if (!m_source.has_value() || !m_target.has_value() || m_append_target || !m_group_hovering || m_group_ready_emitted)
        return {};
    if (now_ms - m_hover_started_at_ms < m_config.group_dwell_ms)
        return {};
    m_group_ready_emitted = true;
    return GroupReady {
        .source = m_source.value(),
        .target = m_target.value(),
        .source_window = m_source_window,
        .target_window = m_target_window,
    };
}

ErrorOr<void> TabStackDragIntent::begin(WebView::ModelItemId source, WebView::SessionWindowId source_window, Point point, u64 now_ms)
{
    cancel();
    if (!m_configuration_valid || !valid_item_id(source) || source_window <= 0 || !valid_point(point))
        return Error::from_string_literal("Invalid tab-stack drag source, configuration, or starting point");
    m_source = source;
    m_source_window = source_window;
    m_last_timestamp_ms = now_ms;
    return {};
}

ErrorOr<Optional<TabStackDragIntent::GroupReady>> TabStackDragIntent::update_hover(Optional<WebView::ModelItemId> target, WebView::SessionWindowId target_window, Rect target_rect, Point point, u64 now_ms)
{
    if (!m_source.has_value())
        return Error::from_string_literal("Cannot update a tab-stack drag without an active source");
    if (!timestamp_is_valid(now_ms))
        return Error::from_string_literal("Tab-stack drag timestamp moved backwards; drag was canceled");
    if (!valid_point(point)) {
        reset_hover();
        return Error::from_string_literal("Invalid tab-stack drag pointer position");
    }
    if (!target.has_value()) {
        reset_hover();
        return Optional<GroupReady> {};
    }
    if (!valid_item_id(target.value()) || target_window <= 0 || !valid_rect(target_rect)) {
        reset_hover();
        return Error::from_string_literal("Invalid tab-stack drag target or geometry");
    }
    if (target.value() == m_source.value()) {
        reset_hover();
        return Error::from_string_literal("A tab-stack drag cannot target its own source");
    }
    if (!contains(target_rect, point)) {
        reset_hover();
        return Optional<GroupReady> {};
    }

    if (!m_target.has_value() || m_target.value() != target.value() || m_target_window != target_window || !m_target_rect.has_value() || m_target_rect.value() != target_rect) {
        restart_hover(target.value(), target_window, target_rect, point, now_ms);
        return Optional<GroupReady> {};
    }

    auto in_group_zone = is_in_group_zone(target_rect, point);
    if (!in_group_zone) {
        // Keep the insertion target, but an edge hover is never a grouping dwell.
        m_group_hovering = false;
        m_group_ready_emitted = false;
        m_append_target = false;
        return Optional<GroupReady> {};
    }
    auto dx = point.x - m_hover_anchor.x;
    auto dy = point.y - m_hover_anchor.y;
    if (!m_group_hovering || std::hypot(dx, dy) > m_config.hover_slop) {
        m_hover_anchor = point;
        m_hover_started_at_ms = now_ms;
        m_group_hovering = true;
        m_group_ready_emitted = false;
        return Optional<GroupReady> {};
    }
    return maybe_group_ready(now_ms);
}

ErrorOr<Optional<TabStackDragIntent::GroupReady>> TabStackDragIntent::update_append_hover(Optional<WebView::StackId> destination_parent, size_t destination_index, WebView::SessionWindowId target_window, Rect row_rect, Point point, u64 now_ms)
{
    if (!m_source.has_value())
        return Error::from_string_literal("Cannot update a tab-stack drag without an active source");
    if (!timestamp_is_valid(now_ms))
        return Error::from_string_literal("Tab-stack drag timestamp moved backwards; drag was canceled");
    if (target_window <= 0 || !valid_rect(row_rect) || !valid_point(point) || !contains(row_rect, point)) {
        reset_hover();
        return Optional<GroupReady> {};
    }
    if (!m_target.has_value() || !m_append_target || m_append_parent != destination_parent || m_append_index != destination_index
        || m_target_window != target_window || !m_target_rect.has_value() || m_target_rect.value() != row_rect) {
        m_target = m_source.value();
        m_target_window = target_window;
        m_target_rect = row_rect;
        m_append_target = true;
        m_append_parent = destination_parent;
        m_append_index = destination_index;
        m_group_hovering = false;
        m_group_ready_emitted = false;
    }
    return Optional<GroupReady> {};
}

ErrorOr<Optional<TabStackDragIntent::GroupReady>> TabStackDragIntent::advance(Point point, u64 now_ms)
{
    if (!m_source.has_value())
        return Error::from_string_literal("Cannot advance a tab-stack drag without an active source");
    if (!timestamp_is_valid(now_ms))
        return Error::from_string_literal("Tab-stack drag timestamp moved backwards; drag was canceled");
    if (!valid_point(point)) {
        cancel();
        return Error::from_string_literal("Invalid tab-stack drag pointer position; drag was canceled");
    }
    if (!m_target.has_value() || !m_target_rect.has_value())
        return Optional<GroupReady> {};
    if (m_append_target) {
        if (!contains(m_target_rect.value(), point))
            reset_hover();
        return Optional<GroupReady> {};
    }
    if (!contains(m_target_rect.value(), point)) {
        reset_hover();
        return Optional<GroupReady> {};
    }
    auto rect = m_target_rect.value();
    if (!is_in_group_zone(rect, point)) {
        m_group_hovering = false;
        m_group_ready_emitted = false;
        return Optional<GroupReady> {};
    }
    auto dx = point.x - m_hover_anchor.x;
    auto dy = point.y - m_hover_anchor.y;
    if (!m_group_hovering || std::hypot(dx, dy) > m_config.hover_slop) {
        m_hover_anchor = point;
        m_hover_started_at_ms = now_ms;
        m_group_hovering = true;
        m_group_ready_emitted = false;
        return Optional<GroupReady> {};
    }
    return maybe_group_ready(now_ms);
}

ErrorOr<Optional<TabStackDragIntent::DropIntent>> TabStackDragIntent::drop(Point point, u64 now_ms)
{
    if (!m_source.has_value())
        return Error::from_string_literal("Cannot drop without an active tab-stack drag");
    auto ready = advance(point, now_ms);
    if (ready.is_error())
        return ready.release_error();
    if (!m_target.has_value() || !m_target_rect.has_value()) {
        cancel();
        return Optional<DropIntent> {};
    }

    auto rect = m_target_rect.value();
    auto source = m_source.value();
    auto target = m_target.value();
    auto source_window = m_source_window;
    auto target_window = m_target_window;
    auto coordinate = m_config.axis == Axis::Horizontal ? point.x : point.y;
    auto center = m_config.axis == Axis::Horizontal ? rect.x + rect.width / 2 : rect.y + rect.height / 2;
    auto kind = m_append_target ? DropKind::Append : (m_config.grouping_enabled && m_group_ready_emitted ? DropKind::Group : DropKind::Reorder);
    auto destination_parent = m_append_parent;
    auto destination_index = m_append_index;
    cancel();
    return DropIntent {
        .kind = kind,
        .source = source,
        .target = target,
        .source_window = source_window,
        .target_window = target_window,
        .side = coordinate < center ? Side::Before : Side::After,
        .destination_parent = destination_parent,
        .destination_index = destination_index,
    };
}

double TabStackDragIntent::group_progress(u64 now_ms) const
{
    if (!m_config.grouping_enabled || !m_source.has_value() || !m_target.has_value() || !m_group_hovering || m_append_target)
        return 0.0;
    if (m_group_ready_emitted)
        return 1.0;
    if (now_ms <= m_hover_started_at_ms)
        return 0.0;
    auto elapsed = now_ms - m_hover_started_at_ms;
    return min(1.0, static_cast<double>(elapsed) / static_cast<double>(m_config.group_dwell_ms));
}

void TabStackDragIntent::cancel()
{
    m_source.clear();
    m_source_window = 0;
    reset_hover();
    m_last_timestamp_ms = 0;
}

}
