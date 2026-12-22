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
#include <LibWebView/Settings.h>

#include <QAbstractScrollArea>
#include <QIcon>
#include <QPixmap>
#include <QPointer>
#include <QPoint>
#include <QString>

class QDragEnterEvent;
class QDragLeaveEvent;
class QDragMoveEvent;
class QLabel;
class QDropEvent;
class QMimeData;
class QObject;
class QTimer;
class QToolButton;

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
        GroupPending,
        ReorderBefore,
        ReorderAfter,
    };

    enum class CloseButtonPolicy : u8 {
        SelectedOrHover,
        Always,
    };

    enum class CloseButtonSide : u8 {
        Left,
        Right,
    };

    enum class OverflowMode : u8 {
        ShrinkThenScroll,
        FixedWidthScroll,
    };

    struct PresentationOptions {
        bool show_close_button { true };
        bool reserve_close_space { false };
        CloseButtonPolicy close_button_policy { CloseButtonPolicy::SelectedOrHover };
        CloseButtonSide close_button_side { CloseButtonSide::Right };
        OverflowMode overflow_mode { OverflowMode::ShrinkThenScroll };
        int active_tab_minimum_width { 60 };
        bool compact_tab_style { false };
        bool compact_tab_titles { false };
        bool hide_pinned_tab_titles { false };
        int preferred_horizontal_item_width { 184 };
        Optional<int> maximum_horizontal_item_width {};
        bool expand_horizontal_items { false };
        WebView::HorizontalTabAlignment horizontal_alignment { WebView::HorizontalTabAlignment::Left };
        int vertical_item_height { 32 };
        int horizontal_row_height { 36 };
        bool align_next_close_button { true };
        bool remove_tab_spacing_when_maximized { false };
        bool tabs_on_top { false };
        bool stacking_enabled { true };
        u64 stacking_drop_delay_ms { 450 };
        bool dim_hibernated_tabs { true };
        bool reduced_emojis { true };
        bool show_unread_indicators { true };
        WebView::TabUnreadIndicatorStyle unread_indicator_style { WebView::TabUnreadIndicatorStyle::Dot };
        bool show_tab_thumbnails { false };
        bool show_tab_preview_popup { true };
        bool show_tab_memory_usage { false };
        int tab_thumbnail_height { 32 };
        bool selection_enabled { true };
        bool include_active_tab_in_initial_selection { true };
        WebView::TabLoadProgressMode load_progress_mode { WebView::TabLoadProgressMode::FaviconSpinner };
        bool switch_tabs_by_scrolling { false };
    };

    struct DragEvent {
        enum class Kind : u8 {
            Started,
            FallbackStarted,
            Moved,
            Dropped,
            Canceled,
        };

        Kind kind { Kind::Moved };
        WebView::ModelItemId source;
        QPoint global_position;
    };

    using ItemCallback = Function<void(WebView::ModelItemId)>;
    using DoubleClickCallback = Function<void(WebView::ModelItemId)>;
    using PlainLeafClickCallback = Function<void(WebView::SessionTabId)>;
    using GeometryChangeCallback = Function<void()>;
    using ContextCallback = Function<void(WebView::ModelItemId, QPoint)>;
    // direction is -1 for the previous direct sibling and +1 for the next.
    using ReorderCallback = Function<void(WebView::ModelItemId, int direction)>;
    using DragCallback = Function<void(DragEvent const&)>;
    using NativeDragTicketCallback = Function<Optional<String>(WebView::ModelItemId)>;
    using NativeDragEventCallback = Function<bool(StringView, QPoint, Optional<WebView::ModelItemId>, bool is_drop)>;
    using NativeDragFinishCallback = Function<void(StringView, bool accepted)>;
    // Supplies a cached icon for a tab without materializing it; called only for painted rows.
    using IconProvider = Function<QIcon(WebView::SessionTabId)>;
    using LoadingProvider = Function<bool(WebView::SessionTabId)>;
    using AttentionProvider = Function<bool(WebView::SessionTabId)>;
    using ThumbnailProvider = Function<Optional<QPixmap>(WebView::SessionTabId, QSize)>;
    using MemoryDetailsProvider = Function<QString(WebView::SessionTabId)>;
    struct AudioState {
        QIcon icon;
        QString tooltip;
        QString accessible_state;
    };
    using AudioProvider = Function<Optional<AudioState>(WebView::SessionTabId)>;
    using AudioToggleCallback = Function<void(WebView::SessionTabId)>;
    using CycleCallback = Function<void(int direction)>;

    TabStripView(WebView::TabModel const&, WebView::SessionWindowId, QWidget* parent = nullptr);
    virtual ~TabStripView() override;

    void set_projection(Axis, Optional<WebView::StackId> root = {}, bool expand_nested = true);
    // Horizontal projections list direct children unless nesting is enabled, which shows descendants inline
    // (accordion). Persisted collapse bits do not control the open navigation path.
    void set_horizontal_nesting(bool, Optional<Vector<WebView::StackId>> expanded_stacks = {});
    bool horizontal_nesting() const { return m_horizontal_nesting; }
    // A compact stack header names the tab it would activate, so the hidden children stay identifiable.
    void set_stack_headers_show_active_tab(bool);
    void set_presentation_options(PresentationOptions);
    PresentationOptions const& presentation_options() const { return m_presentation_options; }
    // A child-row action uses trailing blank space when available and stays reachable during overflow.
    void set_trailing_action_button(QToolButton*);
    bool trailing_action_button_contains_global(QPoint) const;
    // Standalone strips retain immediate edge scrolling. Composite owners can disable it and
    // provide one coordinated timer for multiple managed rows.
    void set_drag_autoscroll_enabled(bool enabled) { m_drag_autoscroll_enabled = enabled; }
    bool drag_autoscroll_enabled() const { return m_drag_autoscroll_enabled; }
    void refresh(WebView::TabModelDelta const&);
    void set_selected(Optional<WebView::ModelItemId>);
    Optional<WebView::ModelItemId> selected() const { return m_selected; }
    Optional<WebView::ModelItemId> focus_id() const { return m_focus_id; }
    Vector<WebView::SessionTabId> selected_tab_ids() const;
    void clear_multi_selection();
    void ensure_visible(WebView::ModelItemId);

    size_t projection_count() const { return m_projection.size(); }
    size_t projection_content_extent() const;
    // Width the projection would request before viewport fitting; used by its owner to avoid a self-limiting viewport.
    size_t preferred_projection_content_extent() const;
    int visible_horizontal_content_end() const;
    void set_on_horizontal_content_end_changed(GeometryChangeCallback callback) { m_on_horizontal_content_end_changed = AK::move(callback); }
    void set_horizontal_tabs_at_bottom(bool value)
    {
        m_horizontal_tabs_at_bottom = value;
        viewport()->update();
    }
    bool projects(WebView::ModelItemId item) const { return index_of(item).has_value(); }
    size_t last_painted_count() const { return m_last_painted_count; }
    size_t projection_rebuild_count() const { return m_projection_rebuild_count; }
    VisibleRange visible_range() const;
    Optional<WebView::ModelItemId> item_at(QPoint viewport_position) const;
    Optional<WebView::ModelItemId> item_at_global(QPoint global_position) const;
    Optional<QRect> item_rect_global(WebView::ModelItemId) const;
    Optional<WebView::ModelItemId> drag_feedback_item() const { return m_drag_feedback_item; }
    Optional<DragFeedback> drag_feedback() const { return m_drag_feedback; }
    void set_drag_feedback(Optional<WebView::ModelItemId>, Optional<DragFeedback>, double group_progress = 0.0, QString hint = {});
    void set_append_drop_feedback(bool enabled);
    QPixmap drag_preview(WebView::ModelItemId, QPoint& hot_spot) const;
    static Optional<String> ticket_from_drag_payload(QObject const* source, QMimeData const&);

    void set_on_activate(ItemCallback callback) { m_on_activate = AK::move(callback); }
    void set_on_leaf_double_clicked(DoubleClickCallback callback) { m_on_leaf_double_clicked = AK::move(callback); }
    void set_on_plain_leaf_clicked(PlainLeafClickCallback callback) { m_on_plain_leaf_clicked = AK::move(callback); }
    void set_on_geometry_changed(GeometryChangeCallback callback) { m_on_geometry_changed = AK::move(callback); }
    void set_on_context_requested(ContextCallback callback) { m_on_context_requested = AK::move(callback); }
    void set_on_reorder_requested(ReorderCallback callback) { m_on_reorder_requested = AK::move(callback); }
    void set_on_close_requested(ItemCallback callback) { m_on_close_requested = AK::move(callback); }
    void set_on_drag_event(DragCallback callback) { m_on_drag_event = AK::move(callback); }
    void set_native_drag_callbacks(NativeDragTicketCallback ticket, NativeDragEventCallback event, NativeDragFinishCallback finish)
    {
        m_native_drag_ticket_callback = AK::move(ticket);
        m_native_drag_event_callback = AK::move(event);
        m_native_drag_finish_callback = AK::move(finish);
    }
    void set_icon_provider(IconProvider provider)
    {
        m_icon_provider = AK::move(provider);
        viewport()->update();
    }
    void set_loading_provider(LoadingProvider provider)
    {
        m_loading_provider = AK::move(provider);
        refresh_loading_activity();
        viewport()->update();
    }
    void refresh_loading_activity();
    void set_attention_provider(AttentionProvider provider) { m_attention_provider = AK::move(provider); viewport()->update(); }
    void set_thumbnail_provider(ThumbnailProvider provider) { m_thumbnail_provider = AK::move(provider); m_inline_thumbnail_cache.clear(); viewport()->update(); }
    void set_memory_details_provider(MemoryDetailsProvider provider) { m_memory_details_provider = AK::move(provider); }
    void set_audio_provider(AudioProvider provider) { m_audio_provider = AK::move(provider); viewport()->update(); }
    void set_on_audio_toggle(AudioToggleCallback callback) { m_on_audio_toggle = AK::move(callback); }
    void refresh_audio_state()
    {
        rebuild_short_widths();
        update_scrollbars();
        viewport()->update();
    }
    void set_cycle_callback(CycleCallback callback) { m_cycle_callback = AK::move(callback); }
    void refresh_hover_preview();

protected:
    void paintEvent(QPaintEvent*) override;
    void resizeEvent(QResizeEvent*) override;
    void changeEvent(QEvent*) override;
    void scrollContentsBy(int, int) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void mouseReleaseEvent(QMouseEvent*) override;
    void mouseDoubleClickEvent(QMouseEvent*) override;
    void dragEnterEvent(QDragEnterEvent*) override;
    void dragMoveEvent(QDragMoveEvent*) override;
    void dragLeaveEvent(QDragLeaveEvent*) override;
    void dropEvent(QDropEvent*) override;
    bool viewportEvent(QEvent*) override;
    void focusOutEvent(QFocusEvent*) override;
    void hideEvent(QHideEvent*) override;
    bool event(QEvent*) override;
    void leaveEvent(QEvent*) override;
    void keyPressEvent(QKeyEvent*) override;
    void wheelEvent(QWheelEvent*) override;

private:
    friend class TabStripViewTestAccess;
    friend class TabStripItemAccessible;
    friend class TabStripViewAccessible;

    struct ProjectionItem {
        WebView::ModelItemId id;
        size_t depth { 0 };
        Optional<size_t> parent_projection_index {};
        Vector<size_t> child_projection_indexes {};
        size_t leaf_count { 0 };
    };

    void rebuild_projection();
    void update_trailing_action_button_geometry();
    void update_scrollbars();
    void repair_selection();
    void prune_multi_selection();
    void invalidate_removed_accessible_items();
    void invalidate_all_accessible_items();
    void schedule_hover_preview();
    void hide_hover_preview();
    void clear_hover_state();
    void update_item(Optional<WebView::ModelItemId>);
    bool hover_preview_interaction_is_blocked() const;
    void notify_accessible_structure_changed();
    void notify_accessible_selection_changed();
    void notify_accessible_item_name_changed(WebView::ModelItemId);
    void cancel_pointer_drag();
    bool start_native_drag(WebView::ModelItemId);
    bool dispatch_native_drag_payload(QObject const* source, QMimeData const&, QPoint global_position, Optional<WebView::ModelItemId>, bool is_drop);
    void select_range_to(WebView::ModelItemId);
    TabStripItemAccessible* accessible_item(WebView::ModelItemId);
    Optional<WebView::ModelItemId> accessible_item_at_global_position(QPoint) const;
    Optional<size_t> index_of(WebView::ModelItemId) const;
    QRect item_rect(size_t index) const;
    QRect close_button_rect(size_t index) const;
    QRect audio_button_rect(size_t index) const;
    Optional<AudioState> audio_state_for(WebView::ModelItemId) const;
    bool close_button_visible(WebView::ModelItemId) const;
    void clear_close_alignment_state();
    void restore_close_alignment();
    void discard_close_alignment();
    void align_next_close_target(QPoint global_position);
    size_t horizontal_item_extent() const;
    bool uses_dense_horizontal_layout() const;
    size_t active_horizontal_extent(size_t base, size_t title_width) const;
    QString label_for(ProjectionItem const&) const;
    QString painted_label_for(ProjectionItem const&) const;
    void rebuild_short_widths();
    bool update_selected_title_width();
    size_t horizontal_alignment_offset() const;
    size_t unaligned_horizontal_item_start(size_t index) const;
    size_t horizontal_item_extent_at(size_t index) const;
    size_t horizontal_item_start(size_t index) const;
    bool horizontal_item_is_active(size_t index) const;
    Optional<size_t> projected_horizontal_index(Optional<WebView::ModelItemId> const&) const;
    size_t viewport_extent() const;

    WebView::TabModel const& m_model;
    WebView::SessionWindowId m_window_id { 0 };
    Axis m_axis { Axis::Horizontal };
    Optional<WebView::StackId> m_root_stack;
    bool m_expand_nested { true };
    bool m_horizontal_nesting { true };
    Optional<Vector<WebView::StackId>> m_inline_expanded_stacks;
    bool m_stack_headers_show_active_tab { false };
    bool m_drag_autoscroll_enabled { true };
    bool m_horizontal_tabs_at_bottom { false };
    Vector<ProjectionItem> m_projection;
    Vector<size_t> m_short_widths;
    Vector<size_t> m_short_width_prefix;
    Vector<size_t> m_short_count_prefix;
    Vector<size_t> m_root_projection_indexes;
    HashMap<WebView::SessionTabId, size_t> m_tab_indexes;
    HashMap<i64, size_t> m_stack_indexes;
    HashMap<u64, TabStripItemAccessible*> m_accessible_items;
    Optional<WebView::ModelItemId> m_selected;
    Optional<WebView::ModelItemId> m_focus_id;
    HashMap<WebView::SessionTabId, bool> m_multi_selection;
    Optional<WebView::ModelItemId> m_selection_anchor;
    Optional<WebView::ModelItemId> m_hovered;
    Optional<WebView::ModelItemId> m_close_button_hovered;
    Optional<WebView::ModelItemId> m_close_button_pressed;
    Optional<WebView::ModelItemId> m_audio_button_hovered;
    Optional<WebView::ModelItemId> m_audio_button_pressed;
    Optional<WebView::ModelItemId> m_close_alignment_waiting_for_removal;
    Optional<QPoint> m_close_alignment_global_position;
    Optional<int> m_close_alignment_original_scroll_value;
    int m_close_alignment_transient_offset { 0 };
    Optional<size_t> m_close_alignment_frozen_base_extent;
    size_t m_close_alignment_frozen_offset { 0 };
    size_t m_close_alignment_frozen_title_width { 0 };
    size_t m_selected_title_width { 0 };
    QString m_measured_title;
    int m_measured_title_advance { 0 };
    Optional<size_t> m_close_alignment_frozen_target_extent;
    Optional<size_t> m_close_alignment_removed_index;
    Optional<size_t> m_close_alignment_target_start;
    Optional<WebView::ModelItemId> m_close_alignment_following_item;
    Optional<WebView::ModelItemId> m_close_alignment_preclose_next_item;
    Optional<WebView::ModelItemId> m_close_alignment_preclose_selected;
    bool m_close_alignment_geometry_frozen { false };
    Optional<WebView::ModelItemId> m_left_pressed_item;
    QPoint m_left_press_position;
    QPoint m_last_drag_global_position;
    bool m_is_dragging { false };
    bool m_selection_gesture_only { false };
    bool m_left_press_was_unmodified { false };
    bool m_native_drag_active { false };
    Optional<WebView::ModelItemId> m_drag_feedback_item;
    Optional<DragFeedback> m_drag_feedback;
    double m_drag_group_progress { 0.0 };
    QString m_drag_feedback_hint;
    bool m_append_drop_feedback { false };
    PresentationOptions m_presentation_options;
    QPointer<QToolButton> m_trailing_action_button;
    int m_trailing_action_reserved_width { 0 };
    size_t m_last_painted_count { 0 };
    size_t m_projection_rebuild_count { 0 };
    ItemCallback m_on_activate;
    DoubleClickCallback m_on_leaf_double_clicked;
    PlainLeafClickCallback m_on_plain_leaf_clicked;
    GeometryChangeCallback m_on_geometry_changed;
    GeometryChangeCallback m_on_horizontal_content_end_changed;
    int m_last_visible_horizontal_content_end { 0 };
    ContextCallback m_on_context_requested;
    ReorderCallback m_on_reorder_requested;
    ItemCallback m_on_close_requested;
    DragCallback m_on_drag_event;
    NativeDragTicketCallback m_native_drag_ticket_callback;
    NativeDragEventCallback m_native_drag_event_callback;
    NativeDragFinishCallback m_native_drag_finish_callback;
    IconProvider m_icon_provider;
    LoadingProvider m_loading_provider;
    AttentionProvider m_attention_provider;
    ThumbnailProvider m_thumbnail_provider;
    MemoryDetailsProvider m_memory_details_provider;
    AudioProvider m_audio_provider;
    AudioToggleCallback m_on_audio_toggle;
    CycleCallback m_cycle_callback;
    int m_wheel_tab_switch_accumulator { 0 };
    bool m_wheel_accumulator_uses_pixels { false };
    QTimer* m_hover_preview_timer { nullptr };
    QFrame* m_hover_preview_popup { nullptr };
    QLabel* m_hover_preview_image { nullptr };
    QLabel* m_hover_preview_text { nullptr };
    struct CachedInlineThumbnail {
        QSize requested_size;
        QPixmap pixmap;
    };
    OrderedHashMap<WebView::SessionTabId, CachedInlineThumbnail> m_inline_thumbnail_cache;
    QTimer* m_loading_activity_timer { nullptr };
    u8 m_loading_activity_phase { 0 };
};

}
