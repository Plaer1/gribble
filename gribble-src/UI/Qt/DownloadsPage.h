/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/JsonArray.h>
#include <UI/Qt/RemoteDownloads.h>

#include <QTimer>
#include <UI/Qt/WebUIPage.h>

namespace Ladybird {

class BrowserWindow;
class DownloadsPage final
    : public WebUIPage
    , public RemoteDownloadsObserver {
public:
    DownloadsPage(u64 web_ui_id, WebView::IsPrivate, Optional<u64> owner_view_id);
    virtual ~DownloadsPage() override;

    virtual void received_message(String const& name, JsonValue const& data) override;

private:
    virtual void download_added(RemoteDownloads::Download const&) override;
    virtual void download_updated(RemoteDownloads::Download const&) override;
    virtual void download_removed(u64, WebView::IsPrivate) override;

    BrowserWindow* owner_window() const;
    void schedule_snapshot();
    bool load_downloads();
    void queue_action(StringView action, JsonArray ids);
    void handle_file_action(String const& id, StringView action);

    WebView::IsPrivate m_is_private { WebView::IsPrivate::No };
    Optional<u64> m_owner_view_id;
    QTimer m_snapshot_timer;
    u64 m_observer_id { 0 };
    bool m_torrent_enabled { false };
    bool m_show_url { true };
    JsonArray m_jobs;
    HashMap<u64, String> m_manager_ids;
};

}
