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

#include <QElapsedTimer>
#include <QPoint>
#include <QWidget>

class QHBoxLayout;
class QToolButton;
class QVBoxLayout;

namespace Ladybird {

class TabStackStrip final : public QWidget {
public:
    enum class Mode : u8 {
        Horizontal,
        Vertical,
    };

    using ActivateCallback = Function<void(WebView::SessionTabId)>;
    using ItemCallback = Function<void(WebView::ModelItemId)>;
    using ContextCallback = Function<void(WebView::ModelItemId, QPoint)>;
    using DropCallback = Function<void(TabStackDragIntent::DropIntent const&)>;

    TabStackStrip(WebView::TabModel const&, WebView::SessionWindowId, QWidget* parent = nullptr);
    virtual ~TabStackStrip() override;

    void set_mode(Mode);
    Mode mode() const { return m_mode; }
    void set_current_tab(WebView::SessionTabId);
    Optional<WebView::SessionTabId> current_tab() const { return m_current_tab; }
    Optional<WebView::StackId> shown_stack() const { return m_shown_stack; }
    Vector<WebView::StackId> const& breadcrumb_path() const { return m_breadcrumb_path; }
    void refresh(WebView::TabModelDelta const&);

    TabStripView& primary_strip() { return *m_primary_strip; }
    TabStripView& secondary_strip() { return *m_secondary_strip; }
    size_t breadcrumb_control_count() const;

    void set_on_activate(ActivateCallback callback) { m_on_activate = AK::move(callback); }
    void set_on_context_requested(ContextCallback callback) { m_on_context_requested = AK::move(callback); }
    void set_on_close_requested(ItemCallback callback) { m_on_close_requested = AK::move(callback); }
    void set_on_stack_toggle_requested(ItemCallback callback) { m_on_stack_toggle_requested = AK::move(callback); }
    void set_on_drop_requested(DropCallback callback) { m_on_drop_requested = AK::move(callback); }

private:
    void handle_user_activation(WebView::ModelItemId);
    void navigate_to_stack(WebView::StackId, bool preserve_current_tab);
    Optional<WebView::SessionTabId> preferred_descendant(WebView::StackId) const;
    bool is_descendant_of(WebView::SessionTabId, WebView::StackId) const;
    Optional<WebView::ModelItemId> direct_child_containing(WebView::SessionTabId, WebView::StackId) const;
    Vector<WebView::StackId> path_to_stack(WebView::StackId) const;
    void repair_navigation_after_change();
    void update_projections_and_selection();
    void update_breadcrumb_controls();
    void forward_requested_actions();
    void handle_drag_event(TabStripView::DragEvent const&);
    void update_drag_target(QPoint global_position, u64 now_ms);
    void update_drag_feedback(QPoint global_position, Optional<QRect> const& target_rect);
    bool model_item_exists_in_window(WebView::ModelItemId) const;
    void cancel_drag();

    WebView::TabModel const& m_model;
    WebView::SessionWindowId m_window_id { 0 };
    Mode m_mode { Mode::Horizontal };
    Mode m_configured_mode { Mode::Horizontal };
    Optional<WebView::StackId> m_configured_secondary_root { WebView::StackId { 0 } };
    TabStripView* m_primary_strip { nullptr };
    TabStripView* m_secondary_strip { nullptr };
    QVBoxLayout* m_layout { nullptr };
    QHBoxLayout* m_breadcrumb_layout { nullptr };
    QToolButton* m_up_button { nullptr };
    Vector<QToolButton*> m_breadcrumb_buttons;
    Vector<WebView::StackId> m_breadcrumb_path;
    TabStackDragIntent m_drag_intent;
    QElapsedTimer m_drag_clock;
    Optional<WebView::ModelItemId> m_drag_source;
    Optional<WebView::ModelItemId> m_drag_target;
    bool m_drag_group_ready { false };
    Optional<WebView::SessionTabId> m_current_tab;
    Optional<WebView::StackId> m_shown_stack;
    ActivateCallback m_on_activate;
    ContextCallback m_on_context_requested;
    ItemCallback m_on_close_requested;
    ItemCallback m_on_stack_toggle_requested;
    DropCallback m_on_drop_requested;
};

}
