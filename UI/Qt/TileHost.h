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

    Optional<size_t> index_of(Tab const&) const;
    Optional<size_t> depth_of_pane(size_t pane_index) const;
    QWidget* build_widget(u32);
    void rebuild_widgets();
    void destroy_tree_widgets();
    void update_pane(Pane&);
    void update_focus_decoration();

    QVBoxLayout* m_root_layout { nullptr };
    QPointer<QWidget> m_root_widget;
    Vector<QPointer<QSplitter>> m_splitters;
    Vector<Pane> m_panes;
    Vector<LayoutNode> m_nodes;
    Optional<u32> m_root_node;
    QPointer<Tab> m_focused_tab;
    bool m_title_bars_visible { true };
};

}
