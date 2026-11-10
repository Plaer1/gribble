/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/Function.h>
#include <AK/HashMap.h>
#include <AK/Optional.h>
#include <AK/Vector.h>
#include <LibWebView/TabModel.h>
#include <UI/Qt/TabStackStrip.h>

#include <QMetaObject>
#include <QPointer>
#include <QWidget>

class QBoxLayout;
class QStackedWidget;

namespace Ladybird {

class LogicalTabWidget final : public QWidget {
public:
    enum class VerticalPosition : u8 {
        Left,
        Right,
    };

    struct HostWidgets {
        QWidget* page { nullptr };
        QWidget* toolbar { nullptr };
    };

    using ItemCallback = Function<void(WebView::ModelItemId)>;
    using ContextCallback = Function<void(WebView::ModelItemId, QPoint)>;
    using ReorderCallback = Function<void(WebView::ModelItemId, int direction)>;
    using ActivateCallback = Function<void(WebView::SessionTabId)>;

    LogicalTabWidget(WebView::TabModel&, WebView::SessionWindowId, QWidget* parent = nullptr);
    virtual ~LogicalTabWidget() override;

    LogicalTabWidget(LogicalTabWidget const&) = delete;
    LogicalTabWidget& operator=(LogicalTabWidget const&) = delete;

    size_t count() const { return m_ordered_tab_ids.size(); }
    size_t live_host_count() const { return m_hosts.size(); }
    WebView::SessionWindowId window_id() const { return m_window_id; }
    Optional<WebView::SessionTabId> id_at_index(size_t) const;
    Optional<size_t> index_of(WebView::SessionTabId) const;
    WebView::TabModelRecord const* record_for_id(WebView::SessionTabId) const;
    QWidget* page_for_id(WebView::SessionTabId) const;
    QWidget* toolbar_for_id(WebView::SessionTabId) const;
    bool has_visible_host() const;

    Optional<WebView::SessionTabId> current_tab_id() const { return m_current_tab_id; }
    void set_current_tab(WebView::SessionTabId);
    void request_activation(WebView::SessionTabId);
    ErrorOr<void> preflight_live_host_attachment(WebView::SessionTabId, QWidget const& page, QWidget const& toolbar) const;
    ErrorOr<void> attach_live_host(WebView::SessionTabId, QWidget& page, QWidget& toolbar);
    Optional<HostWidgets> detach_live_host(WebView::SessionTabId);

    TabStackStrip& tab_strip() { return *m_tab_strip; }
    TabStackStrip::Mode mode() const { return m_tab_strip->mode(); }
    void set_mode(TabStackStrip::Mode);
    void set_vertical_position(VerticalPosition);
    QStackedWidget& live_page_stack() { return *m_live_page_stack; }
    QStackedWidget& live_toolbar_stack() { return *m_live_toolbar_stack; }

    void set_on_activate(ActivateCallback callback) { m_on_activate = AK::move(callback); }
    void set_on_close_requested(ItemCallback callback) { m_on_close_requested = AK::move(callback); }
    void set_on_context_requested(ContextCallback callback) { m_on_context_requested = AK::move(callback); }
    void set_on_reorder_requested(ReorderCallback callback) { m_on_reorder_requested = AK::move(callback); }
    void set_on_stack_toggle_requested(ItemCallback callback) { m_on_stack_toggle_requested = AK::move(callback); }

private:
    struct LiveHost {
        QPointer<QWidget> page;
        QPointer<QWidget> toolbar;
        QMetaObject::Connection page_destroyed_connection {};
        QMetaObject::Connection toolbar_destroyed_connection {};
        u64 attachment_generation { 0 };
    };

    void model_changed(WebView::TabModelDelta const&);
    void rebuild_logical_order();
    bool has_structural_or_pin_change(WebView::TabModelDelta const&) const;
    bool widget_is_attached_elsewhere(QWidget const&) const;
    void clear_visible_hosts();
    void show_current_host_if_present();
    void remove_invalid_hosts();
    void widget_destroyed(WebView::SessionTabId, u64 attachment_generation, bool page_is_destroying);

    WebView::TabModel& m_model;
    WebView::SessionWindowId m_window_id { 0 };
    WebView::TabModel::ChangeObserverId m_model_observer_id { 0 };
    TabStackStrip* m_tab_strip { nullptr };
    QWidget* m_content_column { nullptr };
    QStackedWidget* m_live_page_stack { nullptr };
    QStackedWidget* m_live_toolbar_stack { nullptr };
    QWidget* m_empty_page_placeholder { nullptr };
    QBoxLayout* m_layout { nullptr };
    Vector<WebView::SessionTabId> m_ordered_tab_ids;
    HashMap<WebView::SessionTabId, size_t> m_index_by_id;
    HashMap<WebView::SessionTabId, bool> m_pinned_by_id;
    HashMap<WebView::SessionTabId, LiveHost> m_hosts;
    Optional<WebView::SessionTabId> m_current_tab_id;
    VerticalPosition m_vertical_position { VerticalPosition::Left };
    u64 m_next_attachment_generation { 1 };
    ActivateCallback m_on_activate;
    ItemCallback m_on_close_requested;
    ContextCallback m_on_context_requested;
    ReorderCallback m_on_reorder_requested;
    ItemCallback m_on_stack_toggle_requested;
};

}
