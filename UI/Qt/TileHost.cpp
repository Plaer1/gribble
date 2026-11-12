/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <AK/HashMap.h>
#include <AK/StdLibExtras.h>
#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QEvent>
#include <QHBoxLayout>
#include <QLabel>
#include <QPixmap>
#include <QSplitter>
#include <QStyle>
#include <QToolButton>
#include <QTimer>
#include <QWindow>
#include <QVBoxLayout>
#include <UI/Qt/TileHost.h>

namespace Ladybird {

TileHost::TileHost(TabWidget&, QWidget* parent)
    : QWidget(parent)
{
    setObjectName("LadybirdTileHost");
    setStyleSheet(QStringLiteral("QWidget#LadybirdTilePane { border: 1px solid palette(mid); } QWidget#LadybirdTilePane[focused=\"true\"] { border: 2px solid palette(highlight); }"));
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
    title->setTextInteractionFlags(Qt::NoTextInteraction);
    title_layout->addWidget(title, 1);
    auto* close = new QToolButton(title_bar);
    close->setObjectName("LadybirdUntileButton");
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
        delete removed_pane.container;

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

    if (!qEnvironmentVariableIsSet("GRIBBLE_TILE_NATIVE_GEOMETRY_DIAG") || m_native_geometry_diagnostic_queued_or_emitted)
        return;
    m_native_geometry_diagnostic_queued_or_emitted = true;
    QTimer::singleShot(0, this, [this] {
        auto log_widget = [](QString const& label, QWidget const* widget) {
            if (!widget) {
                qWarning().noquote() << "[tile-native-geometry]" << label << "<null>";
                return;
            }
            auto global_rect = QRect(widget->mapToGlobal(QPoint {}), widget->size());
            auto* handle = widget->windowHandle();
            qWarning().noquote() << "[tile-native-geometry]" << label
                                 << "widget=" << static_cast<void const*>(widget)
                                 << "parent=" << static_cast<void const*>(widget->parentWidget())
                                 << "parent-type=" << (widget->parentWidget() ? widget->parentWidget()->metaObject()->className() : "<none>")
                                 << "geom=" << widget->geometry()
                                 << "global=" << global_rect
                                 << "visible=" << widget->isVisible()
                                 << "hidden=" << widget->isHidden()
                                 << "native-attr=" << widget->testAttribute(Qt::WA_NativeWindow)
                                 << "internal-win-id=" << widget->internalWinId()
                                 << "window-handle=" << static_cast<void const*>(handle)
                                 << "window-geom=" << (handle ? handle->geometry() : QRect {})
                                 << "window-visible=" << (handle && handle->isVisible());
        };

        auto* top_level = window();
        log_widget(QStringLiteral("tile-host"), this);
        log_widget(QStringLiteral("window-toolbar-container"), top_level->findChild<QWidget*>(QStringLiteral("LadybirdToolbarContainer")));
        log_widget(QStringLiteral("navigation-toolbar"), top_level->findChild<QWidget*>(QStringLiteral("LadybirdNavigationToolbar")));
        for (size_t i = 0; i < m_panes.size(); ++i) {
            auto const& pane = m_panes[i];
            auto pane_label = QStringLiteral("pane-%1").arg(i);
            log_widget(pane_label + QStringLiteral("-container"), pane.container);
            log_widget(pane_label + QStringLiteral("-tab-shell"), pane.tab);
            log_widget(pane_label + QStringLiteral("-view"), pane.view);
            log_widget(pane_label + QStringLiteral("-location-edit"), pane.tab ? &pane.tab->location_edit() : nullptr);
            log_widget(pane_label + QStringLiteral("-title-bar"), pane.title_bar);
        }

        if (qEnvironmentVariableIsSet("GRIBBLE_TILE_NATIVE_GEOMETRY_GRAB")) {
            auto prefix = QDir::temp().filePath(QStringLiteral("gribble-tile-geometry-%1").arg(QCoreApplication::applicationPid()));
            auto host_path = prefix + QStringLiteral("-tile-host.png");
            auto window_path = prefix + QStringLiteral("-window.png");
            auto host_image = grab();
            auto window_image = top_level->grab();
            auto host_saved = host_image.save(host_path, "PNG");
            auto window_saved = window_image.save(window_path, "PNG");
            qWarning().noquote() << "[tile-native-geometry] widget-grabs"
                                 << "tile-host=" << host_path << host_image.size() << "saved=" << host_saved
                                 << "window=" << window_path << window_image.size() << "saved=" << window_saved;
        }
    });
}

void TileHost::update_pane(Pane& pane)
{
    if (!pane.tab)
        return;
    if (pane.title)
        pane.title->setText(pane.tab->title());
    if (pane.title_bar)
        pane.title_bar->setVisible(m_title_bars_visible);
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

}
