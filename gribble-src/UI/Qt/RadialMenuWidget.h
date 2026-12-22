/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Function.h>
#include <LibWebCommon/Interaction/MouseConfiguration.h>
#include <LibWebView/ContextMenuRequest.h>
#include <UI/Qt/RadialMenuGeometry.h>
#include <UI/Qt/RadialMenuStructure.h>

#include <QElapsedTimer>
#include <QIcon>
#include <QMetaObject>
#include <QPointer>
#include <QRegion>
#include <QString>
#include <QTimer>
#include <QWidget>

class QAction;
class QMenu;
class QMouseEvent;
class QPaintEvent;
class QKeyEvent;
class QHideEvent;
class QWheelEvent;

namespace Ladybird {

class BuddyWidget;

class RadialMenuWidget final : public QWidget {
public:
    using Shortcut = Web::Interaction::RadialMenuEntry;

    RadialMenuWidget(QWidget& owner, QMenu& native_menu, Web::Interaction::RadialMenuConfiguration options,
        Vector<Shortcut> shortcuts, WebView::ContextMenuRequest request, bool custom_actions_allowed,
        Function<void(QAction*)> on_native_action, Function<void(Shortcut const&)> on_shortcut,
        Function<void()> on_cancel);
    virtual ~RadialMenuWidget() override;

    void open_at(QPoint global_anchor);
    void replace_native_menu(QMenu&);
    void cancel();
    bool is_open() const { return isVisible(); }

protected:
    virtual void paintEvent(QPaintEvent*) override;
    virtual void mouseMoveEvent(QMouseEvent*) override;
    virtual void mousePressEvent(QMouseEvent*) override;
    virtual void mouseReleaseEvent(QMouseEvent*) override;
    virtual void keyPressEvent(QKeyEvent*) override;
    virtual void wheelEvent(QWheelEvent*) override;
    virtual bool event(QEvent*) override;
    virtual void hideEvent(QHideEvent*) override;

private:
    enum class ItemKind : u8 {
        Category,
        MainMenu,
        NativeAction,
        NativeSubmenu,
        ShortcutCommand,
        ShortcutURL,
        ShortcutSubmenu,
        PreviousPage,
        NextPage,
        Back,
        Cancel
    };
    struct Item {
        ItemKind kind { ItemKind::NativeAction };
        QString label;
        QString tooltip;
        QIcon icon;
        bool tint_icon { true };
        QPointer<QAction> action;
        QPointer<QMenu> submenu;
        Shortcut const* shortcut { nullptr };
        bool enabled { true };
        bool checked { false };
        bool checkable { false };
        Optional<RadialHome> home;
        bool hidden_slot { false };
    };
    struct Home {
        RadialHome id;
        Vector<Item> items;
    };
    struct Level {
        QPointer<QMenu> native_menu;
        Vector<Shortcut> const* shortcuts { nullptr };
        Optional<RadialHome> home;
        QString branch_title;
        int page { 0 };
        QPointF parent_node_center;
        QPointF parent_origin;
    };

    void enter_native_menu(QMenu&, QString branch_title, QPointF parent_node_center, QPointF parent_origin);
    void enter_shortcut_menu(
        Vector<Shortcut> const&, QString branch_title, QPointF parent_node_center, QPointF parent_origin);
    void rebuild_items();
    void rebuild_root_items();
    void rebuild_home_items(RadialHome);
    void append_native_menu_items(Vector<Item>&, QMenu&);
    void append_shortcut_item(Vector<Item>&, Shortcut const&);
    void rebuild_geometry();
    void append_browser_controls();
    void group_web_controls();
    int web_parent_index(int) const;
    void layout_web(QRectF const& safe);

    void layout_outer_ring(QRectF const& safe);
    void paint_outer_ring(QPainter&, QPointF center);
    void refresh_action_connections();
    void set_hovered_item(int);
    int hit_test(QPointF) const;
    bool radial_shows_icons() const;
    bool radial_shows_labels() const;
    bool shows_caption(int item_index) const;
    bool is_hidden_slot(qsizetype item_index) const;
    void activate_item(int);
    void return_to_parent();
    void page_by(int);
    void schedule_submenu_if_needed(int);
    void submenu_dwell_timeout();
    void seed_open_offsets(QPointF origin);
    void start_spring();
    void advance_spring();
    bool should_use_motion() const;
    QString center_label() const;
    QRectF branch_title_global_rect() const;
    QRegion opaque_silhouette_region() const;
    struct TintedIcon {
        QPixmap pixmap;
        QSize size;
        QColor color;
        qint64 source_key { 0 };
        qreal ratio { 0 };
    };
    void paint_palette_icon(QPainter&, qsizetype, QIcon const&, QRect, QColor);
    struct NodeTargets {
        QRectF logical_node;
        QRectF logical_caption;
        QRectF rendered_node;
        QRectF rendered_caption;
        QPointF offset;
        bool hovered { false };
        bool valid { false };
    };
    NodeTargets const& targets_for_node(qsizetype) const;
    QRectF rendered_caption_rect(QRectF const& node_rect) const;
    void update_translucent_silhouette_mask();
    void refresh_translucent_silhouette_mask_now();

    QPointer<QMenu> m_current_native_menu;
    Web::Interaction::RadialMenuConfiguration m_options;
    Vector<Shortcut> m_shortcuts;
    Vector<Shortcut> m_web_folders;
    WebView::ContextMenuRequest m_request;
    bool m_custom_actions_allowed { false };
    Vector<Shortcut> const* m_current_shortcuts { nullptr };
    Vector<Level> m_levels;
    Vector<Item> m_items;
    Vector<Home> m_homes;
    Optional<RadialHome> m_current_home;
    QString m_current_branch_title;
    Vector<QMetaObject::Connection> m_action_connections;
    RadialLayoutGeometry m_geometry;
    struct WebLayer {
        RadialLayoutGeometry geometry;
        Vector<Item> items;
        int branch;
        int children;
    };
    Vector<WebLayer> m_web_layers;
    RadialLayoutGeometry m_root_wheel;
    Vector<Item> m_root_items;
    QVector<QPainterPath> m_sectors;
    qreal m_inner_radius { 0 };
    int m_web_children { 0 };
    qreal m_web_reach { 0 };
    int m_root_branch { -1 };
    QVector<QPainterPath> m_connection_paths;
    QVector<TintedIcon> m_tinted_icons;
    mutable QVector<NodeTargets> m_targets;
    mutable QRect m_target_viewport;
    QPoint m_global_anchor;
    QPointF m_last_pointer;
    QPointF m_selection_anchor;
    int m_hovered_item { -1 };
    int m_pressed_item { -1 };
    int m_page { 0 };
    QPointF m_parent_node_center;
    QPointF m_parent_origin;
    int m_submenu_candidate { -1 };
    BuddyWidget* m_buddy { nullptr };
    QTimer m_submenu_timer;
    QTimer m_motion_timer;
    QElapsedTimer m_motion_clock;
    QElapsedTimer m_silhouette_mask_clock;
    QTimer m_silhouette_mask_timer;
    QRegion m_last_silhouette_mask;
    bool m_has_silhouette_blend_state { false };
#if defined(AK_OS_LINUX)
    bool m_silhouette_blends_with_background { true };
#endif
    QVector<QPointF> m_offsets;
    QVector<QPointF> m_velocities;
    bool m_pointer_moved_since_anchor { false };
    Function<void(QAction*)> m_on_native_action;
    Function<void(Shortcut const&)> m_on_shortcut;
    Function<void()> m_on_cancel;
};

} // namespace Ladybird
