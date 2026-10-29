/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Function.h>
#include <AK/HashMap.h>
#include <AK/Optional.h>
#include <AK/StdLibExtras.h>
#include <AK/Vector.h>
#include <LibWebView/TabModel.h>

#include <QAbstractScrollArea>
#include <QPoint>

namespace Ladybird {

class TabStripItemAccessible;
class TabStripViewAccessible;

class TabStripView final : public QAbstractScrollArea {
public:
    enum class Axis {
        Horizontal,
        Vertical,
    };

    struct VisibleRange {
        size_t first { 0 };
        size_t end { 0 };
    };

    enum class DragFeedback : u8 {
        Group,
        ReorderBefore,
        ReorderAfter,
    };

    struct DragEvent {
        enum class Kind : u8 {
            Started,
            Moved,
            Dropped,
            Canceled,
        };

        Kind kind { Kind::Moved };
        WebView::ModelItemId source;
        QPoint global_position;
    };

    using ItemCallback = Function<void(WebView::ModelItemId)>;
    using ContextCallback = Function<void(WebView::ModelItemId, QPoint)>;
    using DragCallback = Function<void(DragEvent const&)>;

    TabStripView(WebView::TabModel const&, WebView::SessionWindowId, QWidget* parent = nullptr);
    virtual ~TabStripView() override;

    void set_projection(Axis, Optional<WebView::StackId> root = {}, bool expand_nested = true);
    void refresh(WebView::TabModelDelta const&);
    void set_selected(Optional<WebView::ModelItemId>);
    Optional<WebView::ModelItemId> selected() const { return m_selected; }
    Optional<WebView::ModelItemId> focus_id() const { return m_focus_id; }
    void ensure_visible(WebView::ModelItemId);

    size_t projection_count() const { return m_projection.size(); }
    size_t last_painted_count() const { return m_last_painted_count; }
    size_t projection_rebuild_count() const { return m_projection_rebuild_count; }
    VisibleRange visible_range() const;
    Optional<WebView::ModelItemId> item_at(QPoint viewport_position) const;
    Optional<WebView::ModelItemId> item_at_global(QPoint global_position) const;
    Optional<QRect> item_rect_global(WebView::ModelItemId) const;
    Optional<WebView::ModelItemId> drag_feedback_item() const { return m_drag_feedback_item; }
    Optional<DragFeedback> drag_feedback() const { return m_drag_feedback; }
    void set_drag_feedback(Optional<WebView::ModelItemId>, Optional<DragFeedback>);

    void set_on_activate(ItemCallback callback) { m_on_activate = AK::move(callback); }
    void set_on_context_requested(ContextCallback callback) { m_on_context_requested = AK::move(callback); }
    void set_on_close_requested(ItemCallback callback) { m_on_close_requested = AK::move(callback); }
    void set_on_stack_toggle_requested(ItemCallback callback) { m_on_stack_toggle_requested = AK::move(callback); }
    void set_on_drag_event(DragCallback callback) { m_on_drag_event = AK::move(callback); }

protected:
    void paintEvent(QPaintEvent*) override;
    void resizeEvent(QResizeEvent*) override;
    void scrollContentsBy(int, int) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void mouseReleaseEvent(QMouseEvent*) override;
    bool viewportEvent(QEvent*) override;
    void focusOutEvent(QFocusEvent*) override;
    void hideEvent(QHideEvent*) override;
    bool event(QEvent*) override;
    void leaveEvent(QEvent*) override;
    void keyPressEvent(QKeyEvent*) override;
    void wheelEvent(QWheelEvent*) override;

private:
    friend class TabStripItemAccessible;
    friend class TabStripViewAccessible;

    struct ProjectionItem {
        WebView::ModelItemId id;
        size_t depth { 0 };
        Optional<size_t> parent_projection_index {};
        Vector<size_t> child_projection_indexes {};
        size_t leaf_count { 0 };
        bool collapsed { false };
    };

    void rebuild_projection();
    void update_scrollbars();
    void repair_selection();
    void invalidate_removed_accessible_items();
    void invalidate_all_accessible_items();
    void notify_accessible_structure_changed();
    void notify_accessible_selection_changed();
    void notify_accessible_item_name_changed(WebView::ModelItemId);
    void notify_accessible_item_state_changed(WebView::ModelItemId);
    void cancel_pointer_drag();
    TabStripItemAccessible* accessible_item(WebView::ModelItemId);
    Optional<WebView::ModelItemId> accessible_item_at_global_position(QPoint) const;
    Optional<size_t> index_of(WebView::ModelItemId) const;
    QRect item_rect(size_t index) const;
    size_t item_extent() const;
    size_t viewport_extent() const;

    WebView::TabModel const& m_model;
    WebView::SessionWindowId m_window_id { 0 };
    Axis m_axis { Axis::Horizontal };
    Optional<WebView::StackId> m_root_stack;
    Optional<bool> m_root_collapsed;
    bool m_expand_nested { true };
    Vector<ProjectionItem> m_projection;
    Vector<size_t> m_root_projection_indexes;
    HashMap<WebView::SessionTabId, size_t> m_tab_indexes;
    HashMap<i64, size_t> m_stack_indexes;
    HashMap<u64, TabStripItemAccessible*> m_accessible_items;
    Optional<WebView::ModelItemId> m_selected;
    Optional<WebView::ModelItemId> m_focus_id;
    Optional<WebView::ModelItemId> m_hovered;
    Optional<WebView::ModelItemId> m_left_pressed_item;
    QPoint m_left_press_position;
    QPoint m_last_drag_global_position;
    bool m_is_dragging { false };
    Optional<WebView::ModelItemId> m_drag_feedback_item;
    Optional<DragFeedback> m_drag_feedback;
    size_t m_last_painted_count { 0 };
    size_t m_projection_rebuild_count { 0 };
    ItemCallback m_on_activate;
    ContextCallback m_on_context_requested;
    ItemCallback m_on_close_requested;
    ItemCallback m_on_stack_toggle_requested;
    DragCallback m_on_drag_event;
};

}
