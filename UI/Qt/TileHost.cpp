/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <AK/HashMap.h>
#include <AK/StdLibExtras.h>
#include <QApplication>
#include <QEvent>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QSplitter>
#include <QStyle>
#include <QToolButton>
#include <QVBoxLayout>
#include <UI/Qt/Theme.h>
#include <UI/Qt/TileHost.h>

namespace Ladybird {

TileHost::TileHost(TabWidget&, QWidget* parent)
    : QWidget(parent)
{
    setObjectName("LadybirdTileHost");
    setStyleSheet(QStringLiteral(
        "QWidget#LadybirdTilePane { border: 1px solid palette(mid); }"
        "QWidget#LadybirdTilePane[focused=\"true\"] { border: 2px solid palette(highlight); }"
        "QWidget#LadybirdTilePane[dropping=\"true\"] { border: 2px dashed palette(highlight); }"));
    update_chrome_palette(Theme::chrome_palette(*this));
    m_root_layout = new QVBoxLayout(this);
    m_root_layout->setContentsMargins(0, 0, 0, 0);
    m_root_layout->setSpacing(0);
    hide();
}

TileHost::~TileHost()
{
    clear();
}

bool TileHost::contains(Tab const& tab) const
{
    return index_of(tab).has_value();
}

Optional<size_t> TileHost::index_of(Tab const& tab) const
{
    for (size_t i = 0; i < m_panes.size(); ++i) {
        if (m_panes[i].tab == &tab)
            return i;
    }
    return {};
}

Optional<size_t> TileHost::depth_of_pane(size_t pane_index) const
{
    if (!m_root_node.has_value())
        return {};
    Optional<size_t> found_depth;
    auto find_depth = [&](auto&& self, u32 node_index, size_t depth) -> void {
        if (node_index >= m_nodes.size() || found_depth.has_value())
            return;
        auto const& node = m_nodes[node_index];
        if (node.pane_index.has_value()) {
            if (node.pane_index.value() == pane_index)
                found_depth = depth;
            return;
        }
        if (node.first_child.has_value())
            self(self, node.first_child.value(), depth + 1);
        if (node.second_child.has_value())
            self(self, node.second_child.value(), depth + 1);
    };
    find_depth(find_depth, m_root_node.value(), 0);
    return found_depth;
}

bool TileHost::can_split_tab(Tab const& tab) const
{
    if (m_panes.size() >= 4)
        return false;
    auto pane_index = index_of(tab);
    if (!pane_index.has_value())
        return false;
    auto depth = depth_of_pane(pane_index.value());
    return depth.has_value() && depth.value() < 2;
}

Vector<SessionTabId> TileHost::visible_tab_ids() const
{
    Vector<SessionTabId> ids;
    ids.ensure_capacity(m_panes.size());
    for (auto const& pane : m_panes) {
        if (pane.tab && pane.tab->session_tab_id().has_value())
            ids.append(*pane.tab->session_tab_id());
    }
    return ids;
}

Optional<SessionTabId> TileHost::focused_tab_id() const
{
    if (!m_focused_tab || !m_focused_tab->session_tab_id().has_value())
        return {};
    return *m_focused_tab->session_tab_id();
}

Tab* TileHost::focused_tab() const
{
    return m_focused_tab;
}

Tab* TileHost::tab_at_position(QPoint position) const
{
    for (auto const& pane : m_panes) {
        if (!pane.tab || !pane.container)
            continue;
        auto pane_rect = QRect(pane.container->mapTo(const_cast<TileHost*>(this), QPoint()), pane.container->size());
        if (pane_rect.contains(position))
            return pane.tab;
    }
    return nullptr;
}

QRect TileHost::pane_rect(Tab const& tab) const
{
    auto pane_index = index_of(tab);
    if (!pane_index.has_value())
        return {};
    auto const& pane = m_panes[pane_index.value()];
    if (!pane.container)
        return {};
    return { pane.container->mapTo(const_cast<TileHost*>(this), QPoint()), pane.container->size() };
}

bool TileHost::add_tab(Tab& tab, Qt::Orientation orientation, Tab* split_target)
{
    if (contains(tab) || m_panes.size() >= 4 || !tab.session_tab_id().has_value())
        return false;
    if (!tab.is_loaded() || tab.view().tab_restore_disposition() == WebView::TabRestoreDisposition::FailedClosed)
        return false;

    auto* pane_container = new QWidget;
    pane_container->setObjectName("LadybirdTilePane");
    pane_container->setMinimumSize(96, 72);
    auto* pane_layout = new QVBoxLayout(pane_container);
    pane_layout->setContentsMargins(0, 0, 0, 0);
    pane_layout->setSpacing(0);
    auto* title_bar = new QWidget(pane_container);
    title_bar->setObjectName("LadybirdTileTitleBar");
    title_bar->setPalette(palette());
    title_bar->setAutoFillBackground(true);
    title_bar->setVisible(m_title_bars_visible);
    auto* title_layout = new QHBoxLayout(title_bar);
    title_layout->setContentsMargins(8, 3, 4, 3);
    title_layout->setSpacing(6);
    auto* favicon = new QLabel(title_bar);
    favicon->setObjectName("LadybirdTileFavicon");
    favicon->setFixedSize(16, 16);
    title_layout->addWidget(favicon);
    auto* title = new QLabel(tab.title(), title_bar);
    title->setObjectName("LadybirdTileTitle");
    title->setPalette(palette());
    title->setTextInteractionFlags(Qt::NoTextInteraction);
    title_layout->addWidget(title, 1);
    auto* close = new QToolButton(title_bar);
    close->setObjectName("LadybirdUntileButton");
    close->setPalette(palette());
    close->setText(QStringLiteral("×"));
    close->setToolTip(QStringLiteral("Remove this pane"));
    close->setAutoRaise(true);
    title_layout->addWidget(close);
    pane_layout->addWidget(title_bar);
    auto& view = tab.detach_view_for_tile(pane_container);
    pane_layout->addWidget(&view, 1);
    view.installEventFilter(this);
    title_bar->installEventFilter(this);
    pane_container->installEventFilter(this);
    m_panes.append({ .tab = &tab, .view = &view, .container = pane_container, .title_bar = title_bar, .favicon = favicon, .title = title, .close_button = close });
    m_panes.last().title_connection = connect(&tab, &Tab::title_changed, this, [this, weak_tab = QPointer<Tab>(&tab)](int, QString const&) {
        if (weak_tab) {
            if (auto index = index_of(*weak_tab); index.has_value())
                update_pane(m_panes[index.value()]);
        }
    });
    m_panes.last().favicon_connection = connect(&tab, &Tab::favicon_changed, this, [this, weak_tab = QPointer<Tab>(&tab)](int, QIcon const&) {
        if (weak_tab) {
            if (auto index = index_of(*weak_tab); index.has_value())
                update_pane(m_panes[index.value()]);
        }
    });
    connect(close, &QToolButton::clicked, this, [this, weak_tab = QPointer<Tab>(&tab)] {
        if (weak_tab && on_remove)
            on_remove(*weak_tab);
    });

    auto pane_index = m_panes.size() - 1;
    if (!m_root_node.has_value()) {
        auto index = static_cast<u32>(m_nodes.size());
        m_nodes.append({ .pane_index = pane_index });
        m_root_node = index;
    } else {
        if (m_panes.size() < 2 || !m_focused_tab) {
            QObject::disconnect(m_panes.last().title_connection);
            QObject::disconnect(m_panes.last().favicon_connection);
            tab.restore_view_from_tile();
            delete pane_container;
            m_panes.take_last();
            return false;
        }
        auto* target_tab = split_target ? split_target : m_focused_tab.data();
        auto target_pane_index = target_tab ? index_of(*target_tab) : Optional<size_t> {};
        if (!target_pane_index.has_value()) {
            QObject::disconnect(m_panes.last().title_connection);
            QObject::disconnect(m_panes.last().favicon_connection);
            tab.restore_view_from_tile();
            delete pane_container;
            m_panes.take_last();
            return false;
        }
        Optional<u32> target_node;
        auto find_target_leaf = [&](auto&& self, u32 node_index) -> void {
            if (node_index >= m_nodes.size())
                return;
            auto const& node = m_nodes[node_index];
            if (node.pane_index.has_value()) {
                if (node.pane_index.value() == target_pane_index.value())
                    target_node = node_index;
                return;
            }
            if (node.first_child.has_value())
                self(self, node.first_child.value());
            if (node.second_child.has_value())
                self(self, node.second_child.value());
        };
        find_target_leaf(find_target_leaf, m_root_node.value());
        if (!target_node.has_value()) {
            QObject::disconnect(m_panes.last().title_connection);
            QObject::disconnect(m_panes.last().favicon_connection);
            tab.restore_view_from_tile();
            delete pane_container;
            m_panes.take_last();
            return false;
        }
        auto target_depth = depth_of_pane(target_pane_index.value());
        if (!target_depth.has_value() || target_depth.value() >= 2) {
            QObject::disconnect(m_panes.last().title_connection);
            QObject::disconnect(m_panes.last().favicon_connection);
            tab.restore_view_from_tile();
            delete pane_container;
            m_panes.take_last();
            return false;
        }
        auto old_pane_index = m_nodes[target_node.value()].pane_index.value();
        auto first_child = static_cast<u32>(m_nodes.size());
        m_nodes.append({ .pane_index = old_pane_index });
        auto second_child = static_cast<u32>(m_nodes.size());
        m_nodes.append({ .pane_index = pane_index });
        m_nodes[target_node.value()] = {
            .axis = orientation == Qt::Horizontal ? WebView::TabModelStackSnapshotTileAxis::Horizontal : WebView::TabModelStackSnapshotTileAxis::Vertical,
            .ratio_basis_points = 5000,
            .first_child = first_child,
            .second_child = second_child,
        };
    }
    if (!m_focused_tab)
        m_focused_tab = &tab;
    rebuild_widgets();
    update_focus_decoration();
    show();
    return true;
}

bool TileHost::remove_tab(Tab& tab)
{
    auto pane_index = index_of(tab);
    if (!pane_index.has_value() || !m_root_node.has_value())
        return false;
    auto removed_index = pane_index.value();
    auto removed_pane = m_panes[removed_index];
    QObject::disconnect(removed_pane.title_connection);
    QObject::disconnect(removed_pane.favicon_connection);
    if (removed_pane.view)
        removed_pane.view->removeEventFilter(this);
    tab.restore_view_from_tile();
    if (removed_pane.container)
        removed_pane.container->setParent(nullptr);
    m_panes.remove(removed_index);
    if (removed_pane.container)
        removed_pane.container->deleteLater();

    Vector<LayoutNode> new_nodes;
    auto rebuild_tree = [&](auto&& self, u32 old_index) -> Optional<u32> {
        if (old_index >= m_nodes.size())
            return {};
        auto old_node = m_nodes[old_index];
        if (old_node.pane_index.has_value()) {
            if (old_node.pane_index.value() == removed_index)
                return {};
            auto new_pane_index = old_node.pane_index.value() > removed_index ? old_node.pane_index.value() - 1 : old_node.pane_index.value();
            auto new_index = static_cast<u32>(new_nodes.size());
            old_node.pane_index = new_pane_index;
            new_nodes.append(old_node);
            return new_index;
        }
        if (!old_node.first_child.has_value() || !old_node.second_child.has_value())
            return {};
        auto first = self(self, old_node.first_child.value());
        auto second = self(self, old_node.second_child.value());
        if (!first.has_value())
            return second;
        if (!second.has_value())
            return first;
        auto new_index = static_cast<u32>(new_nodes.size());
        old_node.first_child = first.value();
        old_node.second_child = second.value();
        new_nodes.append(old_node);
        return new_index;
    };
    m_root_node = rebuild_tree(rebuild_tree, m_root_node.value());
    m_nodes = AK::move(new_nodes);
    if (m_focused_tab == &tab)
        m_focused_tab = m_panes.is_empty() ? nullptr : m_panes[min(removed_index, m_panes.size() - 1)].tab;
    rebuild_widgets();
    update_focus_decoration();
    if (m_panes.is_empty())
        hide();
    return true;
}

void TileHost::clear()
{
    auto* old_root = m_root_widget.data();
    if (old_root) {
        m_root_layout->removeWidget(old_root);
        old_root->setParent(nullptr);
    }
    for (auto& pane : m_panes) {
        QObject::disconnect(pane.title_connection);
        QObject::disconnect(pane.favicon_connection);
        if (pane.view)
            pane.view->removeEventFilter(this);
        if (pane.tab)
            pane.tab->restore_view_from_tile();
        if (pane.container)
            pane.container->setParent(nullptr);
    }
    bool root_is_pane = false;
    for (auto const& pane : m_panes)
        root_is_pane |= pane.container == old_root;
    if (old_root && !root_is_pane)
        delete old_root;
    for (auto& pane : m_panes) {
        if (pane.container)
            delete pane.container;
    }
    m_panes.clear();
    m_nodes.clear();
    m_splitters.clear();
    m_root_widget = nullptr;
    m_root_node.clear();
    m_focused_tab = nullptr;
    hide();
}

void TileHost::focus_tab(Tab& tab)
{
    if (!contains(tab))
        return;
    m_focused_tab = &tab;
    update_focus_decoration();
    if (on_focus)
        on_focus(tab);
}

void TileHost::update_chrome_palette(QPalette const& source_palette)
{
    auto palette = source_palette;
    auto const& colors = Theme::chrome(palette);
    palette.setColor(QPalette::Window, colors.toolbar);
    palette.setColor(QPalette::WindowText, colors.text);
    palette.setColor(QPalette::Text, colors.text);
    palette.setColor(QPalette::Button, colors.toolbar);
    palette.setColor(QPalette::ButtonText, colors.icon);
    setPalette(palette);

    for (auto& pane : m_panes) {
        if (pane.container)
            pane.container->setPalette(palette);
        if (pane.title_bar) {
            pane.title_bar->setPalette(palette);
            pane.title_bar->setAutoFillBackground(true);
        }
        if (pane.title)
            pane.title->setPalette(palette);
        if (pane.close_button)
            pane.close_button->setPalette(palette);
    }
    update();
}

void TileHost::set_title_bars_visible(bool visible)
{
    if (m_title_bars_visible == visible)
        return;
    m_title_bars_visible = visible;
    for (auto& pane : m_panes) {
        if (pane.title_bar)
            pane.title_bar->setVisible(visible);
    }
}

WebView::TabModelStackSnapshotTiling TileHost::tiling_snapshot() const
{
    VERIFY(m_root_node.has_value() && m_panes.size() >= 2 && m_panes.size() <= 4);
    VERIFY(m_focused_tab && m_focused_tab->session_tab_id().has_value());
    WebView::TabModelStackSnapshotTiling tiling;
    tiling.focused_tab = *m_focused_tab->session_tab_id();
    auto serialize_node = [&](auto&& self, u32 index) -> u32 {
        VERIFY(index < m_nodes.size());
        auto const& node = m_nodes[index];
        auto output_index = static_cast<u32>(tiling.nodes.size());
        tiling.nodes.append({});
        if (node.pane_index.has_value()) {
            auto const& pane = m_panes[node.pane_index.value()];
            VERIFY(pane.tab && pane.tab->session_tab_id().has_value());
            tiling.nodes[output_index].tab = *pane.tab->session_tab_id();
            return output_index;
        }
        VERIFY(node.axis.has_value() && node.first_child.has_value() && node.second_child.has_value());
        auto first_child = self(self, node.first_child.value());
        auto second_child = self(self, node.second_child.value());
        tiling.nodes[output_index].axis = node.axis.value();
        tiling.nodes[output_index].ratio_basis_points = node.ratio_basis_points;
        tiling.nodes[output_index].first_child = first_child;
        tiling.nodes[output_index].second_child = second_child;
        return output_index;
    };
    tiling.root_node = serialize_node(serialize_node, m_root_node.value());
    return tiling;
}

bool TileHost::restore_layout(WebView::TabModelStackSnapshotTiling const& tiling, Function<Tab*(SessionTabId)> const& resolve_tab)
{
    if (tiling.nodes.size() < 3 || tiling.nodes.size() > 7 || tiling.root_node >= tiling.nodes.size())
        return false;
    clear();
    HashMap<SessionTabId, size_t> pane_by_id;
    for (auto const& node : tiling.nodes) {
        if (!node.tab.has_value())
            continue;
        auto* tab = resolve_tab(node.tab.value());
        if (!tab || !tab->session_tab_id().has_value() || pane_by_id.contains(node.tab.value())) {
            clear();
            return false;
        }
        if (!tab->is_loaded() || tab->view().tab_restore_disposition() == WebView::TabRestoreDisposition::FailedClosed) {
            clear();
            return false;
        }
        auto* pane_container = new QWidget;
        pane_container->setObjectName("LadybirdTilePane");
        pane_container->setMinimumSize(96, 72);
        auto* pane_layout = new QVBoxLayout(pane_container);
        pane_layout->setContentsMargins(0, 0, 0, 0);
        pane_layout->setSpacing(0);
        auto* title_bar = new QWidget(pane_container);
        title_bar->setObjectName("LadybirdTileTitleBar");
        title_bar->setVisible(m_title_bars_visible);
        auto* title_layout = new QHBoxLayout(title_bar);
        title_layout->setContentsMargins(8, 3, 4, 3);
        title_layout->setSpacing(6);
        auto* favicon = new QLabel(title_bar);
        favicon->setObjectName("LadybirdTileFavicon");
        favicon->setFixedSize(16, 16);
        title_layout->addWidget(favicon);
        auto* title = new QLabel(tab->title(), title_bar);
        title->setObjectName("LadybirdTileTitle");
        title->setTextInteractionFlags(Qt::NoTextInteraction);
        title_layout->addWidget(title, 1);
        auto* close = new QToolButton(title_bar);
        close->setObjectName("LadybirdUntileButton");
        close->setText(QStringLiteral("×"));
        close->setToolTip(QStringLiteral("Remove this pane"));
        close->setAutoRaise(true);
        title_layout->addWidget(close);
        pane_layout->addWidget(title_bar);
        auto& view = tab->detach_view_for_tile(pane_container);
        pane_layout->addWidget(&view, 1);
        view.installEventFilter(this);
        title_bar->installEventFilter(this);
        pane_container->installEventFilter(this);
        auto pane_index = m_panes.size();
        m_panes.append({ .tab = tab, .view = &view, .container = pane_container, .title_bar = title_bar, .favicon = favicon, .title = title, .close_button = close });
        m_panes.last().title_connection = connect(tab, &Tab::title_changed, this, [this, weak_tab = QPointer<Tab>(tab)](int, QString const&) {
            if (weak_tab) {
                if (auto index = index_of(*weak_tab); index.has_value())
                    update_pane(m_panes[index.value()]);
            }
        });
        m_panes.last().favicon_connection = connect(tab, &Tab::favicon_changed, this, [this, weak_tab = QPointer<Tab>(tab)](int, QIcon const&) {
            if (weak_tab) {
                if (auto index = index_of(*weak_tab); index.has_value())
                    update_pane(m_panes[index.value()]);
            }
        });
        connect(close, &QToolButton::clicked, this, [this, weak_tab = QPointer<Tab>(tab)] {
            if (weak_tab && on_remove)
                on_remove(*weak_tab);
        });
        pane_by_id.set(node.tab.value(), pane_index);
    }
    if (m_panes.size() < 2 || m_panes.size() > 4 || !pane_by_id.contains(tiling.focused_tab)) {
        clear();
        return false;
    }

    Vector<LayoutNode> restored_nodes;
    HashMap<u32, bool> visited_nodes;
    HashMap<size_t, bool> restored_panes;
    auto restore_node = [&](auto&& self, u32 index, size_t depth) -> Optional<u32> {
        if (index >= tiling.nodes.size() || depth > 2 || visited_nodes.contains(index))
            return {};
        visited_nodes.set(index, true);
        auto const& saved = tiling.nodes[index];
        auto new_index = static_cast<u32>(restored_nodes.size());
        restored_nodes.append({});
        if (saved.tab.has_value()) {
            auto pane = pane_by_id.find(saved.tab.value());
            if (pane == pane_by_id.end() || restored_panes.contains(pane->value))
                return {};
            restored_panes.set(pane->value, true);
            restored_nodes[new_index].pane_index = pane->value;
            return new_index;
        }
        if (!saved.axis.has_value() || !saved.first_child.has_value() || !saved.second_child.has_value()
            || saved.ratio_basis_points < 100 || saved.ratio_basis_points > 9900)
            return {};
        auto first = self(self, saved.first_child.value(), depth + 1);
        auto second = self(self, saved.second_child.value(), depth + 1);
        if (!first.has_value() || !second.has_value())
            return {};
        restored_nodes[new_index].axis = saved.axis.value();
        restored_nodes[new_index].ratio_basis_points = saved.ratio_basis_points;
        restored_nodes[new_index].first_child = first.value();
        restored_nodes[new_index].second_child = second.value();
        return new_index;
    };
    auto restored_root = restore_node(restore_node, tiling.root_node, 0);
    if (!restored_root.has_value() || visited_nodes.size() != tiling.nodes.size() || restored_panes.size() != m_panes.size()) {
        clear();
        return false;
    }
    m_nodes = AK::move(restored_nodes);
    m_root_node = restored_root.value();
    m_focused_tab = resolve_tab(tiling.focused_tab);
    rebuild_widgets();
    update_focus_decoration();
    show();
    return true;
}

QWidget* TileHost::build_widget(u32 node_index)
{
    VERIFY(node_index < m_nodes.size());
    auto const& node = m_nodes[node_index];
    if (node.pane_index.has_value()) {
        VERIFY(node.pane_index.value() < m_panes.size());
        auto* container = m_panes[node.pane_index.value()].container.data();
        VERIFY(container);
        container->show();
        return container;
    }
    VERIFY(node.axis.has_value() && node.first_child.has_value() && node.second_child.has_value());
    auto orientation = node.axis.value() == WebView::TabModelStackSnapshotTileAxis::Horizontal ? Qt::Horizontal : Qt::Vertical;
    auto* splitter = new QSplitter(orientation);
    splitter->setChildrenCollapsible(false);
    splitter->setObjectName("LadybirdTileSplitter");
    splitter->addWidget(build_widget(node.first_child.value()));
    splitter->addWidget(build_widget(node.second_child.value()));
    m_splitters[node_index] = splitter;
    connect(splitter, &QSplitter::splitterMoved, this, [this, node_index](int, int) {
        if (node_index >= m_nodes.size() || !m_splitters[node_index])
            return;
        auto sizes = m_splitters[node_index]->sizes();
        if (sizes.size() != 2 || sizes[0] + sizes[1] == 0)
            return;
        m_nodes[node_index].ratio_basis_points = static_cast<u16>(clamp(sizes[0] * 10000 / (sizes[0] + sizes[1]), 100, 9900));
        if (on_layout_changed)
            on_layout_changed();
    });
    auto first_size = static_cast<int>(node.ratio_basis_points);
    QList<int> sizes;
    sizes.append(first_size);
    sizes.append(10000 - first_size);
    splitter->setSizes(sizes);
    return splitter;
}

void TileHost::destroy_tree_widgets()
{
    auto* old_root = m_root_widget.data();
    if (!old_root)
        return;
    m_root_layout->removeWidget(old_root);
    old_root->setParent(nullptr);
    for (auto& pane : m_panes) {
        if (pane.container)
            pane.container->setParent(nullptr);
    }
    bool root_is_pane = false;
    for (auto const& pane : m_panes)
        root_is_pane |= pane.container == old_root;
    if (!root_is_pane)
        delete old_root;
    m_root_widget = nullptr;
}

void TileHost::rebuild_widgets()
{
    destroy_tree_widgets();
    if (!m_root_node.has_value()) {
        hide();
        return;
    }
    m_splitters.clear_with_capacity();
    m_splitters.resize(m_nodes.size());
    m_root_widget = build_widget(m_root_node.value());
    m_root_layout->addWidget(m_root_widget);
    show();
}

void TileHost::update_pane(Pane& pane)
{
    if (!pane.tab)
        return;
    if (pane.container)
        pane.container->setPalette(palette());
    if (pane.title_bar) {
        pane.title_bar->setPalette(palette());
        pane.title_bar->setAutoFillBackground(true);
        pane.title_bar->setVisible(m_title_bars_visible);
    }
    if (pane.title) {
        pane.title->setPalette(palette());
        pane.title->setText(pane.tab->title());
    }
    if (pane.close_button)
        pane.close_button->setPalette(palette());
    if (pane.favicon)
        pane.favicon->setPixmap(pane.tab->tab_icon().pixmap(QSize(16, 16)));
    if (pane.container) {
        auto is_focused = m_focused_tab == pane.tab;
        if (pane.container->property("focused").toBool() != is_focused) {
            pane.container->setProperty("focused", is_focused);
            pane.container->style()->unpolish(pane.container);
            pane.container->style()->polish(pane.container);
            pane.container->update();
        }
    }
}

void TileHost::update_focus_decoration()
{
    for (auto& pane : m_panes)
        update_pane(pane);
}

bool TileHost::eventFilter(QObject* watched, QEvent* event)
{
    if (event->type() == QEvent::MouseButtonPress) {
        auto* mouse_event = static_cast<QMouseEvent*>(event);
        if (mouse_event->button() == Qt::LeftButton) {
            for (size_t i = 0; i < m_panes.size(); ++i) {
                if (m_panes[i].title_bar && m_panes[i].title_bar == watched) {
                    begin_pane_drag(i, *m_panes[i].title_bar, mouse_event->globalPosition().toPoint());
                    break;
                }
            }
        }
    } else if (event->type() == QEvent::MouseMove && m_drag_pane_index.has_value() && watched == m_drag_handle.data()) {
        auto* mouse_event = static_cast<QMouseEvent*>(event);
        update_pane_drag(mouse_event->globalPosition().toPoint());
        return m_drag_active;
    } else if (event->type() == QEvent::MouseButtonRelease && m_drag_pane_index.has_value() && watched == m_drag_handle.data()) {
        auto* mouse_event = static_cast<QMouseEvent*>(event);
        if (mouse_event->button() == Qt::LeftButton) {
            update_pane_drag(mouse_event->globalPosition().toPoint());
            bool was_dragging = m_drag_active;
            finish_pane_drag(true);
            return was_dragging;
        }
    }

    if (event->type() == QEvent::FocusIn || event->type() == QEvent::MouseButtonPress) {
        for (auto const& pane : m_panes) {
            if (pane.container == watched || pane.title == watched || pane.view == watched) {
                if (pane.tab)
                    focus_tab(*pane.tab);
                break;
            }
        }
    }
    return QWidget::eventFilter(watched, event);
}

void TileHost::keyPressEvent(QKeyEvent* event)
{
    if (event->key() == Qt::Key_Escape && m_drag_pane_index.has_value()) {
        finish_pane_drag(false);
        return;
    }
    QWidget::keyPressEvent(event);
}

Vector<TileHost::LeafSlot> TileHost::ordered_leaves() const
{
    Vector<LeafSlot> leaves;
    if (!m_root_node.has_value())
        return leaves;
    auto walk = [&](auto&& self, u32 node_index, Optional<Qt::Orientation> parent_axis) -> void {
        if (node_index >= m_nodes.size())
            return;
        auto const& node = m_nodes[node_index];
        if (node.pane_index.has_value()) {
            auto pane_index = node.pane_index.value();
            if (pane_index >= m_panes.size())
                return;
            QRect rect;
            if (m_panes[pane_index].container)
                rect = { m_panes[pane_index].container->mapTo(const_cast<TileHost*>(this), QPoint()), m_panes[pane_index].container->size() };
            leaves.append({ node_index, pane_index, parent_axis.value_or(Qt::Horizontal), rect });
            return;
        }
        auto axis = node.axis.value_or(WebView::TabModelStackSnapshotTileAxis::Horizontal);
        auto orientation = axis == WebView::TabModelStackSnapshotTileAxis::Vertical ? Qt::Vertical : Qt::Horizontal;
        if (node.first_child.has_value())
            self(self, node.first_child.value(), orientation);
        if (node.second_child.has_value())
            self(self, node.second_child.value(), orientation);
    };
    walk(walk, m_root_node.value(), {});
    return leaves;
}

void TileHost::begin_pane_drag(size_t pane_index, QWidget& handle, QPoint press_global)
{
    if (m_drag_pane_index.has_value() || m_panes.size() < 2 || pane_index >= m_panes.size())
        return;
    m_drag_pane_index = pane_index;
    m_drag_handle = &handle;
    m_drag_press_global = press_global;
    m_drag_active = false;
    // The grab keeps every move and the release on the handle regardless of the pointer's path.
    handle.grabMouse();
}

void TileHost::update_pane_drag(QPoint global_position)
{
    if (!m_drag_pane_index.has_value())
        return;
    if (!m_drag_active) {
        if ((global_position - m_drag_press_global).manhattanLength() < QApplication::startDragDistance())
            return;
        m_drag_active = true;
        grabKeyboard();
    }
    auto host_position = mapFromGlobal(global_position);
    auto leaves = ordered_leaves();
    Optional<size_t> hover_pane;
    Optional<size_t> hover_leaf;
    for (size_t i = 0; i < leaves.size(); ++i) {
        if (!leaves[i].rect.contains(host_position))
            continue;
        hover_leaf = i;
        hover_pane = leaves[i].pane_index;
        break;
    }
    if (!hover_leaf.has_value()) {
        m_drop_gap.clear();
        m_drop_swap = false;
        set_drop_decoration({}, {});
        return;
    }
    auto const& rect = leaves[hover_leaf.value()].rect;
    qreal relative = 0.5;
    if (leaves[hover_leaf.value()].parent_axis == Qt::Horizontal && rect.width() > 0)
        relative = static_cast<qreal>(host_position.x() - rect.left()) / rect.width();
    else if (rect.height() > 0)
        relative = static_cast<qreal>(host_position.y() - rect.top()) / rect.height();

    Optional<QRect> gap_rect;
    if (relative < 0.3) {
        m_drop_gap = hover_leaf.value();
        m_drop_swap = false;
        gap_rect = leaves[hover_leaf.value()].parent_axis == Qt::Horizontal
            ? QRect(rect.left() - 2, rect.top(), 4, rect.height())
            : QRect(rect.left(), rect.top() - 2, rect.width(), 4);
    } else if (relative > 0.7) {
        m_drop_gap = hover_leaf.value() + 1;
        m_drop_swap = false;
        gap_rect = leaves[hover_leaf.value()].parent_axis == Qt::Horizontal
            ? QRect(rect.right() - 2, rect.top(), 4, rect.height())
            : QRect(rect.left(), rect.bottom() - 2, rect.width(), 4);
    } else {
        m_drop_gap.clear();
        m_drop_swap = true;
    }
    set_drop_decoration(hover_pane, gap_rect);
}

void TileHost::finish_pane_drag(bool commit)
{
    if (m_drag_pane_index.has_value() && commit && m_drag_active) {
        auto leaves = ordered_leaves();
        Optional<size_t> dragged_leaf;
        for (size_t i = 0; i < leaves.size(); ++i) {
            if (leaves[i].pane_index == m_drag_pane_index.value()) {
                dragged_leaf = i;
                break;
            }
        }
        if (dragged_leaf.has_value()) {
            Vector<size_t> order;
            order.ensure_capacity(leaves.size());
            for (auto const& leaf : leaves)
                order.append(leaf.pane_index);
            auto from = dragged_leaf.value();
            if (m_drop_swap && m_drop_hover_pane.has_value()) {
                auto target = order.find_first_index(m_drop_hover_pane.value());
                if (target.has_value() && target.value() != from)
                    AK::swap(order[from], order[target.value()]);
                apply_reorder(order, leaves);
            } else if (m_drop_gap.has_value()) {
                auto gap = m_drop_gap.value();
                if (gap != from && gap != from + 1) {
                    auto moved = order.take(from);
                    order.insert(gap > from ? gap - 1 : gap, AK::move(moved));
                }
                apply_reorder(order, leaves);
            }
        }
    }
    clear_pane_drag_state();
}

void TileHost::clear_pane_drag_state()
{
    set_drop_decoration({}, {});
    if (m_drag_active)
        releaseKeyboard();
    if (m_drag_handle)
        m_drag_handle->releaseMouse();
    m_drag_pane_index.clear();
    m_drag_handle.clear();
    m_drag_active = false;
    m_drop_hover_pane.clear();
    m_drop_gap.clear();
    m_drop_swap = false;
}

void TileHost::set_drop_decoration(Optional<size_t> hover_pane, Optional<QRect> const& gap_rect)
{
    m_drop_hover_pane = hover_pane;
    for (size_t i = 0; i < m_panes.size(); ++i) {
        if (!m_panes[i].container)
            continue;
        bool dropping = hover_pane.has_value() && hover_pane.value() == i;
        if (m_panes[i].container->property("dropping").toBool() != dropping) {
            m_panes[i].container->setProperty("dropping", dropping);
            m_panes[i].container->style()->unpolish(m_panes[i].container);
            m_panes[i].container->style()->polish(m_panes[i].container);
            m_panes[i].container->update();
        }
    }
    if (!gap_rect.has_value()) {
        if (m_drop_indicator)
            m_drop_indicator->hide();
        return;
    }
    if (!m_drop_indicator) {
        m_drop_indicator = new QWidget(this);
        m_drop_indicator->setObjectName("LadybirdTileDropIndicator");
        m_drop_indicator->setStyleSheet(QStringLiteral("background: palette(highlight);"));
        m_drop_indicator->setAttribute(Qt::WA_TransparentForMouseEvents);
    }
    m_drop_indicator->setGeometry(gap_rect.value());
    m_drop_indicator->show();
    m_drop_indicator->raise();
}

void TileHost::apply_reorder(Vector<size_t> const& new_pane_order, Vector<LeafSlot> const& leaves)
{
    if (new_pane_order.size() != leaves.size())
        return;
    bool changed = false;
    for (size_t i = 0; i < leaves.size(); ++i) {
        auto& node = m_nodes[leaves[i].node_index];
        if (node.pane_index != new_pane_order[i]) {
            node.pane_index = new_pane_order[i];
            changed = true;
        }
    }
    if (!changed)
        return;
    rebuild_widgets();
    update_focus_decoration();
    if (on_layout_changed)
        on_layout_changed();
}

}
