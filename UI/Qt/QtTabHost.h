/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/kmalloc.h>
#include <LibWebView/SessionStore.h>
#include <LibWebView/TabHostRegistry.h>

#include <QPointer>

class QWidget;

namespace Ladybird {

class LogicalTabWidget;
class Tab;

// Registry-owned adapter for one materialized Qt tab. LogicalTabWidget only
// reparents these borrowed widgets while the registry retains this owner.
class QtTabHost final : public WebView::TabHost {
public:
    AK_ALLOC_WITH_KMALLOC;

    QtTabHost(WebView::SessionTabId, Tab&, LogicalTabWidget&);
    virtual ~QtTabHost() override;

    QtTabHost(QtTabHost const&) = delete;
    QtTabHost& operator=(QtTabHost const&) = delete;

    WebView::SessionTabId tab_id() const { return m_tab_id; }
    Tab* tab() const { return m_tab.data(); }
    QWidget* page_widget() const;
    QWidget* toolbar_widget() const;
    void set_logical_tabs_widget(LogicalTabWidget&);
    WebView::ViewImplementation const* view_implementation() const override;

private:
    WebView::SessionTabId m_tab_id { 0 };
    QPointer<Tab> m_tab;
    QPointer<LogicalTabWidget> m_logical_tabs;
    QPointer<QWidget> m_toolbar;
};

}
