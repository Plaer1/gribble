/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <UI/Qt/LogicalTabWidget.h>

#include <AK/Assertions.h>

#include <QBoxLayout>
#include <QStackedWidget>
#include <QVBoxLayout>

namespace Ladybird {

LogicalTabWidget::LogicalTabWidget(WebView::TabModel& model, WebView::SessionWindowId window_id, QWidget* parent)
    : QWidget(parent)
    , m_model(model)
    , m_window_id(window_id)
{
    VERIFY(window_id > 0);

    m_layout = new QBoxLayout(QBoxLayout::TopToBottom, this);
    m_layout->setContentsMargins(0, 0, 0, 0);
    m_layout->setSpacing(0);
    m_tab_strip = new TabStackStrip(m_model, m_window_id, this);
    m_content_column = new QWidget(this);
    auto* content_layout = new QVBoxLayout(m_content_column);
    content_layout->setContentsMargins(0, 0, 0, 0);
    content_layout->setSpacing(0);
    m_live_toolbar_stack = new QStackedWidget(m_content_column);
    m_live_toolbar_stack->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_live_toolbar_stack->hide();
    m_live_page_stack = new QStackedWidget(m_content_column);
    m_empty_page_placeholder = new QWidget(m_live_page_stack);
    m_live_page_stack->addWidget(m_empty_page_placeholder);
    content_layout->addWidget(m_live_toolbar_stack);
    content_layout->addWidget(m_live_page_stack, 1);
    m_layout->addWidget(m_tab_strip);
    m_layout->addWidget(m_content_column, 1);

    m_tab_strip->set_on_activate([this](auto id) { request_activation(id); });
    m_tab_strip->set_on_close_requested([this](auto item) {
        if (m_on_close_requested)
            m_on_close_requested(item);
    });
    m_tab_strip->set_on_context_requested([this](auto item, auto position) {
        if (m_on_context_requested)
            m_on_context_requested(item, position);
    });
    m_tab_strip->set_on_reorder_requested([this](auto item, int direction) {
        if (m_on_reorder_requested)
            m_on_reorder_requested(item, direction);
    });
    m_tab_strip->set_on_stack_toggle_requested([this](auto item) {
        if (m_on_stack_toggle_requested)
            m_on_stack_toggle_requested(item);
    });

    rebuild_logical_order();
    auto observer = m_model.add_change_observer([this](auto const& delta) { model_changed(delta); });
    VERIFY(!observer.is_error());
    m_model_observer_id = observer.release_value();
    clear_visible_hosts();
}

LogicalTabWidget::~LogicalTabWidget()
{
    m_model.remove_change_observer(m_model_observer_id);
    Vector<WebView::SessionTabId> host_ids;
    host_ids.ensure_capacity(m_hosts.size());
    for (auto const& entry : m_hosts)
        host_ids.append(entry.key);
    for (auto id : host_ids)
        (void)detach_live_host(id);
}

Optional<WebView::SessionTabId> LogicalTabWidget::id_at_index(size_t index) const
{
    if (index >= m_ordered_tab_ids.size())
        return {};
    return m_ordered_tab_ids[index];
}

Optional<size_t> LogicalTabWidget::index_of(WebView::SessionTabId id) const
{
    auto it = m_index_by_id.find(id);
    if (it == m_index_by_id.end())
        return {};
    return it->value;
}

WebView::TabModelRecord const* LogicalTabWidget::record_for_id(WebView::SessionTabId id) const
{
    auto* record = m_model.tab(id);
    if (!record || record->window_id != m_window_id)
        return nullptr;
    return record;
}

QWidget* LogicalTabWidget::page_for_id(WebView::SessionTabId id) const
{
    auto it = m_hosts.find(id);
    return it == m_hosts.end() ? nullptr : it->value.page.data();
}

QWidget* LogicalTabWidget::toolbar_for_id(WebView::SessionTabId id) const
{
    auto it = m_hosts.find(id);
    return it == m_hosts.end() ? nullptr : it->value.toolbar.data();
}

bool LogicalTabWidget::has_visible_host() const
{
    if (!m_current_tab_id.has_value())
        return false;
    auto it = m_hosts.find(m_current_tab_id.value());
    return it != m_hosts.end() && it->value.page && it->value.toolbar
        && m_live_page_stack->currentWidget() == it->value.page.data()
        && m_live_toolbar_stack->currentWidget() == it->value.toolbar.data();
}

void LogicalTabWidget::set_current_tab(WebView::SessionTabId id)
{
    if (!record_for_id(id)) {
        m_current_tab_id.clear();
        m_tab_strip->set_current_tab(0);
        clear_visible_hosts();
        return;
    }
    m_current_tab_id = id;
    m_tab_strip->set_current_tab(id);
    show_current_host_if_present();
}

void LogicalTabWidget::request_activation(WebView::SessionTabId id)
{
    if (!record_for_id(id))
        return;
    if (m_on_activate)
        m_on_activate(id);
}

bool LogicalTabWidget::widget_is_attached_elsewhere(QWidget const& widget) const
{
    auto* mutable_widget = const_cast<QWidget*>(&widget);
    if (mutable_widget == this || isAncestorOf(mutable_widget) || mutable_widget->isAncestorOf(this))
        return true;

    // A widget already installed in any stack has another component managing
    // its parent and visibility. Require that component to detach it first.
    for (auto* parent = mutable_widget->parentWidget(); parent; parent = parent->parentWidget()) {
        if (qobject_cast<QStackedWidget*>(parent))
            return true;
    }

    if (m_live_page_stack->indexOf(mutable_widget) >= 0 || m_live_toolbar_stack->indexOf(mutable_widget) >= 0)
        return true;
    for (auto const& entry : m_hosts) {
        if (entry.value.page == &widget || entry.value.toolbar == &widget)
            return true;
    }
    return false;
}

ErrorOr<void> LogicalTabWidget::preflight_live_host_attachment(WebView::SessionTabId id, QWidget const& page, QWidget const& toolbar) const
{
    auto const* record = m_model.tab(id);
    if (!record) {
        dbgln("Rejected live host attachment for tab {}: model record is missing (widget window {})", id, m_window_id);
        return Error::from_string_literal("Live tab host does not belong to this window");
    }
    if (record->window_id != m_window_id) {
        dbgln("Rejected live host attachment for tab {}: record window {} differs from widget window {}", id, record->window_id, m_window_id);
        return Error::from_string_literal("Live tab host does not belong to this window");
    }
    if (&page == &toolbar)
        return Error::from_string_literal("Live tab page and toolbar must be distinct widgets");
    if (m_hosts.contains(id))
        return Error::from_string_literal("A live tab host with this ID is already attached");
    if (widget_is_attached_elsewhere(page))
        return Error::from_string_literal("Live tab page is still attached to another widget");
    if (widget_is_attached_elsewhere(toolbar))
        return Error::from_string_literal("Live tab toolbar is still attached to another widget");
    if (m_next_attachment_generation == 0)
        return Error::from_string_literal("Live tab host attachment generation exhausted");

    return {};
}

ErrorOr<void> LogicalTabWidget::attach_live_host(WebView::SessionTabId id, QWidget& page, QWidget& toolbar)
{
    TRY(preflight_live_host_attachment(id, page, toolbar));

    auto generation = m_next_attachment_generation++;
    m_live_page_stack->addWidget(&page);
    m_live_toolbar_stack->addWidget(&toolbar);
    LiveHost host { .page = &page, .toolbar = &toolbar, .attachment_generation = generation };
    host.page_destroyed_connection = QObject::connect(&page, &QObject::destroyed, this, [this, id, generation] { widget_destroyed(id, generation, true); });
    host.toolbar_destroyed_connection = QObject::connect(&toolbar, &QObject::destroyed, this, [this, id, generation] { widget_destroyed(id, generation, false); });
    m_hosts.set(id, AK::move(host));

    show_current_host_if_present();
    return {};
}

Optional<LogicalTabWidget::HostWidgets> LogicalTabWidget::detach_live_host(WebView::SessionTabId id)
{
    auto it = m_hosts.find(id);
    if (it == m_hosts.end())
        return {};

    auto page = it->value.page;
    auto toolbar = it->value.toolbar;
    QObject::disconnect(it->value.page_destroyed_connection);
    QObject::disconnect(it->value.toolbar_destroyed_connection);
    m_hosts.remove(id);
    if (page)
        m_live_page_stack->removeWidget(page.data());
    if (toolbar)
        m_live_toolbar_stack->removeWidget(toolbar.data());
    if (page)
        page->hide();
    if (toolbar) {
        toolbar->hide();
        toolbar->setParent(page.data());
    }
    if (page)
        page->setParent(nullptr);

    if (m_hosts.is_empty())
        m_live_toolbar_stack->hide();
    show_current_host_if_present();
    return HostWidgets { .page = page.data(), .toolbar = toolbar.data() };
}

void LogicalTabWidget::set_mode(TabStackStrip::Mode mode)
{
    m_tab_strip->set_mode(mode);
    m_layout->setDirection(mode == TabStackStrip::Mode::Horizontal ? QBoxLayout::TopToBottom : (m_vertical_position == VerticalPosition::Left ? QBoxLayout::LeftToRight : QBoxLayout::RightToLeft));
    if (mode == TabStackStrip::Mode::Horizontal) {
        m_tab_strip->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        m_content_column->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    } else {
        m_tab_strip->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);
        m_content_column->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    }
    updateGeometry();
}

void LogicalTabWidget::set_vertical_position(VerticalPosition position)
{
    if (m_vertical_position == position)
        return;
    m_vertical_position = position;
    if (m_tab_strip->mode() == TabStackStrip::Mode::Vertical)
        m_layout->setDirection(position == VerticalPosition::Left ? QBoxLayout::LeftToRight : QBoxLayout::RightToLeft);
    updateGeometry();
}

void LogicalTabWidget::model_changed(WebView::TabModelDelta const& delta)
{
    bool should_rebuild_order = has_structural_or_pin_change(delta);
    m_tab_strip->refresh(delta);
    if (should_rebuild_order)
        rebuild_logical_order();
    remove_invalid_hosts();

    if (m_current_tab_id.has_value() && !record_for_id(m_current_tab_id.value())) {
        m_current_tab_id.clear();
        m_tab_strip->set_current_tab(0);
    }
    show_current_host_if_present();
}

bool LogicalTabWidget::has_structural_or_pin_change(WebView::TabModelDelta const& delta) const
{
    if (!delta.inserted.is_empty() || !delta.removed.is_empty() || !delta.moved.is_empty())
        return true;
    for (auto item : delta.updated) {
        if (item.kind != WebView::ModelItemId::Kind::Tab)
            continue;
        auto* record = record_for_id(item.value);
        auto old_pinned = m_pinned_by_id.find(item.value);
        if (record && (old_pinned == m_pinned_by_id.end() || old_pinned->value != record->pinned))
            return true;
    }
    return false;
}

void LogicalTabWidget::rebuild_logical_order()
{
    Vector<WebView::SessionTabId> pinned_ids;
    Vector<WebView::SessionTabId> other_ids;
    Vector<WebView::ModelItemId> pending;
    auto roots = m_model.children(m_window_id);
    for (size_t index = roots.size(); index > 0; --index)
        pending.append(roots[index - 1]);

    m_pinned_by_id.clear();
    while (!pending.is_empty()) {
        auto item = pending.take_last();
        if (item.kind == WebView::ModelItemId::Kind::Tab) {
            auto* record = record_for_id(item.value);
            if (!record)
                continue;
            m_pinned_by_id.set(record->id, record->pinned);
            (record->pinned ? pinned_ids : other_ids).append(record->id);
            continue;
        }
        if (item.kind != WebView::ModelItemId::Kind::Stack)
            continue;
        auto* stack = m_model.stack({ item.value });
        if (!stack || stack->window_id != m_window_id)
            continue;
        auto children = m_model.children(m_window_id, stack->id);
        for (size_t index = children.size(); index > 0; --index)
            pending.append(children[index - 1]);
    }

    m_ordered_tab_ids.clear();
    m_ordered_tab_ids.ensure_capacity(pinned_ids.size() + other_ids.size());
    for (auto id : pinned_ids)
        m_ordered_tab_ids.append(id);
    for (auto id : other_ids)
        m_ordered_tab_ids.append(id);

    m_index_by_id.clear();
    for (size_t index = 0; index < m_ordered_tab_ids.size(); ++index)
        m_index_by_id.set(m_ordered_tab_ids[index], index);
}

void LogicalTabWidget::clear_visible_hosts()
{
    m_live_page_stack->setCurrentWidget(m_empty_page_placeholder);
    m_live_toolbar_stack->setCurrentIndex(-1);
    m_live_toolbar_stack->hide();
}

void LogicalTabWidget::show_current_host_if_present()
{
    if (!m_current_tab_id.has_value()) {
        clear_visible_hosts();
        return;
    }
    auto it = m_hosts.find(m_current_tab_id.value());
    if (it == m_hosts.end() || !it->value.page || !it->value.toolbar) {
        clear_visible_hosts();
        return;
    }
    m_live_page_stack->setCurrentWidget(it->value.page.data());
    m_live_toolbar_stack->setCurrentWidget(it->value.toolbar.data());
    m_live_toolbar_stack->show();
}

void LogicalTabWidget::remove_invalid_hosts()
{
    Vector<WebView::SessionTabId> invalid_ids;
    invalid_ids.ensure_capacity(m_hosts.size());
    for (auto const& entry : m_hosts) {
        auto* record = record_for_id(entry.key);
        if (!record || !entry.value.page || !entry.value.toolbar)
            invalid_ids.append(entry.key);
    }
    for (auto id : invalid_ids)
        (void)detach_live_host(id);
}

void LogicalTabWidget::widget_destroyed(WebView::SessionTabId id, u64 attachment_generation, bool page_is_destroying)
{
    auto it = m_hosts.find(id);
    if (it == m_hosts.end() || it->value.attachment_generation != attachment_generation)
        return;

    auto page = it->value.page;
    auto toolbar = it->value.toolbar;
    QObject::disconnect(it->value.page_destroyed_connection);
    QObject::disconnect(it->value.toolbar_destroyed_connection);
    m_hosts.remove(id);

    if (page_is_destroying) {
        // The page is in its destructor. Never make the surviving toolbar a
        // child of that dying object; its external owner can reclaim it.
        if (toolbar) {
            m_live_toolbar_stack->removeWidget(toolbar.data());
            toolbar->hide();
            toolbar->setParent(nullptr);
        }
    } else if (page) {
        m_live_page_stack->removeWidget(page.data());
        page->hide();
        page->setParent(nullptr);
    }

    if (m_hosts.is_empty())
        m_live_toolbar_stack->hide();
    show_current_host_if_present();
}

}
