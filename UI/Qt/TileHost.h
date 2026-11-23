/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#pragma once

#include <AK/Function.h>
#include <AK/Optional.h>
#include <AK/Vector.h>
#include <LibWebView/TabModelSnapshot.h>
#include <QMetaObject>
#include <QPalette>
#include <QPoint>
#include <QPointer>
#include <QRect>
#include <QWidget>
#include <UI/Qt/Tab.h>

class QLabel;
class QSplitter;
class QToolButton;
class QVBoxLayout;

namespace Ladybird {

class TabWidget;

// Hosts the existing WebContentView widgets in a bounded 2–4 leaf split tree. Tab pages and
// native tab order remain in TabWidget's QStackedWidget.
class TileHost final : public QWidget {
    Q_OBJECT

public:
    AK_ALLOC_WITH_KMALLOC;
    explicit TileHost(TabWidget&, QWidget* parent = nullptr);
    virtual ~TileHost() override;

    // How many panes one tile host holds; the split tree's shape is unbounded below this count.
    static constexpr size_t MAX_PANES = WebView::TabModelStackSnapshotTiling::maximum_panes;

    bool contains(Tab const&) const;
    size_t tile_count() const { return m_panes.size(); }
    bool can_split_tab(Tab const&) const;
    Vector<SessionTabId> visible_tab_ids() const;
    Optional<SessionTabId> focused_tab_id() const;
    Tab* focused_tab() const;
    Tab* tab_at_position(QPoint) const;
    QRect pane_rect(Tab const&) const;
    bool add_tab(Tab&, Qt::Orientation, Tab* split_target = nullptr);
    bool remove_tab(Tab&);
    void clear();
    void focus_tab(Tab&);
    void set_title_bars_visible(bool);
    void update_chrome_palette(QPalette const&);
    WebView::TabModelStackSnapshotTiling tiling_snapshot() const;
    bool restore_layout(WebView::TabModelStackSnapshotTiling const&, Function<Tab*(SessionTabId)> const&);

    Function<void(Tab&)> on_focus;
    Function<void(Tab&)> on_remove;
    Function<void()> on_layout_changed;

protected:
    virtual bool eventFilter(QObject*, QEvent*) override;
    virtual void keyPressEvent(QKeyEvent*) override;

private:
    struct Pane {
        QPointer<Tab> tab {};
        QPointer<WebContentView> view {};
        QPointer<QWidget> container {};
        QPointer<QWidget> title_bar {};
        QPointer<QLabel> favicon {};
        QPointer<QLabel> title {};
        QPointer<QToolButton> close_button {};
        QMetaObject::Connection title_connection {};
        QMetaObject::Connection favicon_connection {};
    };
    struct LayoutNode {
        Optional<size_t> pane_index {};
        Optional<WebView::TabModelStackSnapshotTileAxis> axis {};
        u16 ratio_basis_points { 5000 };
        Optional<u32> first_child {};
        Optional<u32> second_child {};
    };
    // A leaf in visual order (in-order walk of the split tree), with the axis its pane is split along.
    struct LeafSlot {
        u32 node_index { 0 };
        size_t pane_index { 0 };
        Qt::Orientation parent_axis { Qt::Horizontal };
        QRect rect;
    };

    Optional<size_t> index_of(Tab const&) const;
    QWidget* build_widget(u32);
    void rebuild_widgets();
    void destroy_tree_widgets();
    void update_pane(Pane&);
    void update_focus_decoration();

    Vector<LeafSlot> ordered_leaves() const;
    void begin_pane_drag(size_t pane_index, QWidget& handle, QPoint press_global);
    void update_pane_drag(QPoint global_position);
    void finish_pane_drag(bool commit);
    void clear_pane_drag_state();
    void set_drop_decoration(Optional<size_t> hover_pane, Optional<QRect> const& gap_rect);
    void apply_reorder(Vector<size_t> const& new_pane_order, Vector<LeafSlot> const& leaves);

    QVBoxLayout* m_root_layout { nullptr };
    QPointer<QWidget> m_root_widget;
    Vector<QPointer<QSplitter>> m_splitters;
    Vector<Pane> m_panes;
    Vector<LayoutNode> m_nodes;
    Optional<u32> m_root_node;
    QPointer<Tab> m_focused_tab;
    bool m_title_bars_visible { true };

    Optional<size_t> m_drag_pane_index;
    QPointer<QWidget> m_drag_handle;
    QPoint m_drag_press_global;
    bool m_drag_active { false };
    Optional<size_t> m_drop_hover_pane;
    Optional<size_t> m_drop_gap;
    bool m_drop_swap { false };
    QPointer<QWidget> m_drop_indicator;
};

}
