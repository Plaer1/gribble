/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <UI/Qt/QtTabHost.h>

#include <UI/Qt/LogicalTabWidget.h>
#include <UI/Qt/Tab.h>

#include <AK/Assertions.h>

namespace Ladybird {

QtTabHost::QtTabHost(WebView::SessionTabId tab_id, Tab& tab, LogicalTabWidget& logical_tabs)
    : m_tab_id(tab_id)
    , m_tab(&tab)
    , m_logical_tabs(&logical_tabs)
    , m_toolbar(tab.toolbar_container())
{
    VERIFY(tab_id > 0);
    tab.set_toolbar_container_in_tab_layout(false);
    tab.setParent(nullptr);
}

QtTabHost::~QtTabHost()
{
    if (m_logical_tabs)
        (void)m_logical_tabs->detach_live_host(m_tab_id);

    auto* tab = m_tab.data();
    auto* toolbar = m_toolbar.data();
    if (tab) {
        // Detach leaves the toolbar as a child of the page so deleting the
        // registry-owned page also deletes its toolbar container.
        delete tab;
        m_tab.clear();
        m_toolbar.clear();
        return;
    }

    // The page can be destroyed externally while its toolbar survives. The
    // LogicalTabWidget's destruction hook unparents it; the registry still
    // owns this adapter and cleans up that remaining widget here.
    delete toolbar;
}

QWidget* QtTabHost::page_widget() const
{
    return m_tab.data();
}

QWidget* QtTabHost::toolbar_widget() const
{
    return m_toolbar.data();
}

void QtTabHost::set_logical_tabs_widget(LogicalTabWidget& logical_tabs)
{
    m_logical_tabs = &logical_tabs;
}

WebView::ViewImplementation const* QtTabHost::view_implementation() const
{
    auto* tab = m_tab.data();
    if (!tab || !tab->is_loaded())
        return nullptr;
    return &tab->view();
}

}
