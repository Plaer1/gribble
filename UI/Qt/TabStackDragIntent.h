/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/Optional.h>
#include <LibWebView/TabModel.h>

namespace Ladybird {

// Deterministic drag intent only. A caller owns geometry, timestamps and model
// validation; this type never changes the model or creates a widget/host.
class TabStackDragIntent {
public:
    enum class Axis : u8 {
        Horizontal,
        Vertical,
    };

    enum class DropKind : u8 {
        Reorder,
        Group,
        Append,
    };

    enum class Side : u8 {
        Before,
        After,
    };

    struct Point {
        double x { 0 };
        double y { 0 };
    };

    struct Rect {
        double x { 0 };
        double y { 0 };
        double width { 0 };
        double height { 0 };

        bool operator==(Rect const&) const = default;
    };

    struct Config {
        u64 group_dwell_ms { 450 };
        double hover_slop { 4 };
        Axis axis { Axis::Horizontal };
        bool grouping_enabled { true };
    };

    struct GroupReady {
        WebView::ModelItemId source;
        WebView::ModelItemId target;
        WebView::SessionWindowId source_window { 0 };
        WebView::SessionWindowId target_window { 0 };
    };

    struct DropIntent {
        DropKind kind { DropKind::Reorder };
        WebView::ModelItemId source;
        WebView::ModelItemId target;
        WebView::SessionWindowId source_window { 0 };
        WebView::SessionWindowId target_window { 0 };
        Side side { Side::Before };
        Optional<WebView::StackId> destination_parent;
        size_t destination_index { 0 };
    };

    TabStackDragIntent();
    explicit TabStackDragIntent(Config);

    ErrorOr<void> begin(WebView::ModelItemId source, WebView::SessionWindowId source_window, Point, u64 now_ms);
    // A null target clears hover intent. A valid target whose rect does not
    // contain the pointer also clears it. Target/geometry changes restart dwell.
    ErrorOr<Optional<GroupReady>> update_hover(Optional<WebView::ModelItemId> target, WebView::SessionWindowId target_window, Rect target_rect, Point, u64 now_ms);
    ErrorOr<Optional<GroupReady>> update_append_hover(Optional<WebView::StackId> destination_parent, size_t destination_index, WebView::SessionWindowId target_window, Rect row_rect, Point, u64 now_ms);
    ErrorOr<Optional<GroupReady>> advance(Point, u64 now_ms);
    ErrorOr<Optional<DropIntent>> drop(Point, u64 now_ms);
    void cancel();

    bool is_dragging() const { return m_source.has_value(); }
    bool is_group_ready() const { return m_group_ready_emitted; }
    double group_progress(u64 now_ms) const;

private:
    static bool valid_item_id(WebView::ModelItemId);
    static bool valid_point(Point);
    static bool valid_rect(Rect);
    bool contains(Rect, Point) const;
    bool is_in_group_zone(Rect, Point) const;
    bool timestamp_is_valid(u64);
    void reset_hover();
    void restart_hover(WebView::ModelItemId, WebView::SessionWindowId, Rect, Point, u64);
    Optional<GroupReady> maybe_group_ready(u64 now_ms);

    Config m_config;
    Optional<WebView::ModelItemId> m_source;
    WebView::SessionWindowId m_source_window { 0 };
    Optional<WebView::ModelItemId> m_target;
    WebView::SessionWindowId m_target_window { 0 };
    Optional<Rect> m_target_rect;
    Point m_hover_anchor;
    u64 m_hover_started_at_ms { 0 };
    u64 m_last_timestamp_ms { 0 };
    bool m_group_ready_emitted { false };
    bool m_group_hovering { false };
    bool m_append_target { false };
    Optional<WebView::StackId> m_append_parent;
    size_t m_append_index { 0 };
    bool m_configuration_valid { false };
};

}
