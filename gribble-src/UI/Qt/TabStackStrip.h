/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Function.h>
#include <AK/Optional.h>
#include <AK/Vector.h>
#include <LibWebView/TabModel.h>
#include <UI/Qt/TabStackDragIntent.h>
#include <UI/Qt/TabStripView.h>
#include <UI/Qt/TabWindowDragRegistry.h>

#include <QElapsedTimer>
#include <QFrame>
#include <QPoint>
#include <QPalette>
#include <QPointer>
#include <QWidget>

class QHBoxLayout;
class QLabel;
class QLayout;
class QMimeData;
class QObject;
class QPalette;
class QTimer;
class QToolButton;
class QVariantAnimation;
class QVBoxLayout;

namespace Ladybird {

class TabStackStrip final : public QWidget {
public:
    enum class Mode : u8 {
        Horizontal,
        Vertical,
    };

    // How a horizontal strip presents stacks: a second row for the selected stack (two-level), stacks
    // expanded inline in one row (accordion), or one header per stack whose tabs open in a popup list (compact).
    enum class StackPresentation : u8 {
        TwoLevel,
        Accordion,
        Compact,
    };

    using ActivateCallback = Function<void(WebView::SessionTabId)>;
    using DoubleClickCallback = Function<void(WebView::SessionTabId)>;
    using PlainLeafClickCallback = Function<void(WebView::SessionTabId)>;
    using GeometryChangeCallback = Function<void()>;
    using ItemCallback = Function<void(WebView::ModelItemId)>;
    using NewTabInStackCallback = Function<void(WebView::StackId)>;
    using CycleCallback = Function<void(int direction)>;
    using ContextCallback = Function<void(WebView::ModelItemId, QPoint)>;
    using ReorderCallback = Function<void(WebView::ModelItemId, int direction)>;
    using DropCallback = Function<void(TabStackDragIntent::DropIntent const&)>;
    using NativeDragTicketCallback = Function<Optional<String>(WebView::ModelItemId)>;
    using NativeDragResolveCallback = Function<Optional<TabWindowDragRegistry::Source>(StringView, bool consume)>;
    using NativeCrossWindowDropCallback = Function<bool(TabWindowDragRegistry::Source const&, QPoint, bool is_primary, bool is_drop)>;
    using NativeContentDropCallback = Function<bool(TabWindowDragRegistry::Source const&, QPoint, bool is_drop)>;
    using NativeDragFinishCallback = Function<void(StringView, bool accepted)>;
    using AudioProvider = TabStripView::AudioProvider;
    using AudioToggleCallback = TabStripView::AudioToggleCallback;

    TabStackStrip(WebView::TabModel const&, WebView::SessionWindowId, QWidget* parent = nullptr);
    virtual ~TabStackStrip() override;

    void set_mode(Mode);
    Mode mode() const { return m_mode; }
    void set_horizontal_tabs_at_bottom(bool);
    void set_close_transition_active(bool);
    void apply_chrome_palette(QPalette const&);
    void set_presentation_options(TabStripView::PresentationOptions);
    TabStripView::PresentationOptions const& presentation_options() const { return m_presentation_options; }
    void set_stack_presentation(StackPresentation);
    StackPresentation stack_presentation() const { return m_stack_presentation; }
    // The compact popup is one virtualized list rooted at a stack; it exists only while shown.
    void show_compact_stack_popup(WebView::StackId);
    TabStripView* compact_stack_popup_strip() const;
    void close_compact_stack_popup();
    void set_current_tab(WebView::SessionTabId);
    Optional<WebView::SessionTabId> current_tab() const { return m_current_tab; }
    Optional<WebView::StackId> shown_stack() const { return m_shown_stack; }
    Vector<WebView::StackId> const& breadcrumb_path() const { return m_breadcrumb_path; }
    Vector<WebView::SessionTabId> selected_tab_ids() const;
    // The active logical rows for the current presentation. Compact popup views remain
    // separate; tabs themselves stay owned by TabWidget.
    Vector<TabStripView*> visible_projection_views() const;
    size_t intermediate_strip_count() const;
    TabStripView* intermediate_strip_at(size_t index) const;
    void clear_multi_selection();
    void refresh(WebView::TabModelDelta const&);
    void set_primary_width(Optional<int>);
    void set_primary_host(QWidget*);

    TabStripView& primary_strip() { return *m_primary_strip; }
    TabStripView& secondary_strip() { return *m_secondary_strip; }
    size_t breadcrumb_control_count() const;

    void set_on_activate(ActivateCallback callback) { m_on_activate = AK::move(callback); }
    void set_cycle_callback(CycleCallback callback)
    {
        m_cycle_callback = AK::move(callback);
        forward_requested_actions();
        if (auto* popup = compact_stack_popup_strip()) {
            popup->set_cycle_callback([this](int direction) {
                if (m_cycle_callback)
                    m_cycle_callback(direction);
            });
        }
    }
    void set_on_leaf_double_clicked(DoubleClickCallback callback) { m_on_leaf_double_clicked = AK::move(callback); }
    void set_on_plain_leaf_clicked(PlainLeafClickCallback callback);
    void set_on_geometry_changed(GeometryChangeCallback callback);
    void set_on_new_tab_in_stack(NewTabInStackCallback callback) { m_on_new_tab_in_stack = AK::move(callback); }
    void set_on_context_requested(ContextCallback callback) { m_on_context_requested = AK::move(callback); }
    void set_on_reorder_requested(ReorderCallback callback) { m_on_reorder_requested = AK::move(callback); }
    void set_on_close_requested(ItemCallback callback) { m_on_close_requested = AK::move(callback); }
    void set_on_drop_requested(DropCallback callback) { m_on_drop_requested = AK::move(callback); }
    void set_native_drag_callbacks(NativeDragTicketCallback ticket, NativeDragResolveCallback resolve, NativeCrossWindowDropCallback cross_drop, NativeDragFinishCallback finish, NativeContentDropCallback content_drop = {});
    bool dispatch_native_content_drop(QObject const* source, QMimeData const&, QPoint global_position, bool is_drop);
    void set_icon_provider(Function<QIcon(WebView::SessionTabId)> provider);
    void set_loading_provider(Function<bool(WebView::SessionTabId)> provider);
    void set_attention_provider(Function<bool(WebView::SessionTabId)> provider);
    void set_thumbnail_provider(Function<Optional<QPixmap>(WebView::SessionTabId, QSize)> provider);
    void set_memory_details_provider(Function<QString(WebView::SessionTabId)> provider);
    void set_audio_provider(AudioProvider provider);
    void set_on_audio_toggle(AudioToggleCallback callback) { m_on_audio_toggle = AK::move(callback); forward_requested_actions(); }
    void refresh_audio_state();

private:
    struct ChildRowTransition {
        TabStripView* view { nullptr };
        QVariantAnimation* animation { nullptr };
        int full_height { 0 };
        bool target_visible { false };
    };

    void handle_user_activation(WebView::ModelItemId);
    void connect_new_tab_button(QToolButton&, TabStripView&);
    Optional<WebView::StackId> new_tab_target(TabStripView const&) const;
    void navigate_to_stack(WebView::StackId, bool preserve_current_tab);
    Optional<WebView::SessionTabId> preferred_descendant(WebView::StackId) const;
    bool is_descendant_of(WebView::SessionTabId, WebView::StackId) const;
    Optional<WebView::ModelItemId> direct_child_containing(WebView::SessionTabId, WebView::StackId) const;
    Vector<WebView::StackId> path_to_stack(WebView::StackId) const;
    void repair_navigation_after_change();
    void update_projections_and_selection();
    void update_breadcrumb_controls();
    void update_horizontal_row_heights();
    void register_child_row_transition(TabStripView&);
    ChildRowTransition* child_row_transition(TabStripView&);
    void set_child_row_height(TabStripView&, int height);
    void set_child_row_visible(TabStripView&, bool visible);
    void apply_projection_row_palettes();
    Vector<TabStripView*> all_projection_views() const;
    void configure_projection_view(TabStripView&, bool is_primary);
    void apply_providers_to_projection_view(TabStripView&);
    void ensure_intermediate_strip_count(size_t);
    void forward_requested_actions();
    void handle_drag_event(TabStripView::DragEvent const&);
    void update_drag_target(QPoint global_position, u64 now_ms);
    void update_drag_feedback(QPoint global_position, Optional<QRect> const& target_rect);
    void update_drag_timer();
    void advance_drag_timer();
    bool model_item_exists_in_window(WebView::ModelItemId) const;
    void cancel_drag();
    bool handle_native_drag_event(StringView, QPoint, Optional<WebView::ModelItemId>, bool is_drop, bool is_primary);

    WebView::TabModel const& m_model;
    WebView::SessionWindowId m_window_id { 0 };
    Mode m_mode { Mode::Horizontal };
    StackPresentation m_stack_presentation { StackPresentation::TwoLevel };
    bool m_horizontal_tabs_at_bottom { false };
    bool m_close_transition_active { false };
    QPalette m_base_chrome_palette;
    bool m_has_chrome_palette { false };
    QPointer<QFrame> m_compact_popup;
    QLabel* m_drag_ghost { nullptr };
    QPoint m_drag_ghost_hot_spot;
    TabStripView* m_compact_popup_strip { nullptr };
    Mode m_configured_mode { Mode::Horizontal };
    Optional<WebView::StackId> m_configured_secondary_root { WebView::StackId { 0 } };
    QPointer<TabStripView> m_primary_strip;
    TabStripView* m_secondary_strip { nullptr };
    QToolButton* m_secondary_new_tab_button { nullptr };
    Vector<TabStripView*> m_intermediate_strips;
    Vector<ChildRowTransition> m_child_row_transitions;
    Vector<QToolButton*> m_intermediate_new_tab_buttons;
    Vector<WebView::StackId> m_configured_intermediate_roots;
    QVBoxLayout* m_layout { nullptr };
    QHBoxLayout* m_breadcrumb_layout { nullptr };
    QToolButton* m_up_button { nullptr };
    Vector<QToolButton*> m_breadcrumb_buttons;
    Vector<WebView::StackId> m_breadcrumb_path;
    TabStackDragIntent m_drag_intent;
    QElapsedTimer m_drag_clock;
    QTimer* m_drag_timer { nullptr };
    QPoint m_drag_pointer_global;
    Optional<WebView::ModelItemId> m_drag_source;
    Optional<WebView::ModelItemId> m_drag_target;
    QPointer<TabStripView> m_drag_append_view;
    bool m_drag_append_target { false };
    bool m_drag_group_ready { false };
    TabStripView::PresentationOptions m_presentation_options;
    Optional<WebView::SessionTabId> m_current_tab;
    Optional<WebView::StackId> m_current_tab_parent_stack;
    Optional<WebView::StackId> m_shown_stack;
    bool m_explicit_stack_navigation { false };
    ActivateCallback m_on_activate;
    CycleCallback m_cycle_callback;
    DoubleClickCallback m_on_leaf_double_clicked;
    PlainLeafClickCallback m_on_plain_leaf_clicked;
    GeometryChangeCallback m_on_geometry_changed;
    Optional<WebView::StackId> m_pressed_new_tab_stack;
    NewTabInStackCallback m_on_new_tab_in_stack;
    ContextCallback m_on_context_requested;
    ReorderCallback m_on_reorder_requested;
    ItemCallback m_on_close_requested;
    DropCallback m_on_drop_requested;
    NativeDragTicketCallback m_native_drag_ticket_callback;
    NativeDragResolveCallback m_native_drag_resolve_callback;
    NativeCrossWindowDropCallback m_native_cross_window_drop_callback;
    NativeContentDropCallback m_native_content_drop_callback;
    NativeDragFinishCallback m_native_drag_finish_callback;
    Function<QIcon(WebView::SessionTabId)> m_icon_provider;
    Function<bool(WebView::SessionTabId)> m_loading_provider;
    Function<bool(WebView::SessionTabId)> m_attention_provider;
    Function<Optional<QPixmap>(WebView::SessionTabId, QSize)> m_thumbnail_provider;
    Function<QString(WebView::SessionTabId)> m_memory_details_provider;
    AudioProvider m_audio_provider;
    AudioToggleCallback m_on_audio_toggle;
};

}
