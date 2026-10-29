/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <LibWebView/BookmarkStore.h>
#include <LibWebView/WebUI.h>

namespace WebView {

class DashboardStore;

class NewTabUI
    : public WebUI
    , public BookmarkStoreObserver {
    WEB_UI(NewTabUI);

private:
    virtual void register_interfaces() override;
    virtual void bookmarks_changed() override;

    Optional<DashboardStore&> ensure_dashboard_store();
    void load_dashboard();
    void save_dashboard(JsonValue const&);
    void reset_dashboard(JsonValue const&);
    void get_dashboard_stats();

    u64 m_last_dashboard_revision { 0 };
};

}
