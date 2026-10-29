/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/ByteString.h>
#include <AK/Error.h>
#include <AK/NonnullOwnPtr.h>
#include <AK/OwnPtr.h>
#include <AK/RefCounted.h>
#include <AK/Types.h>
#include <AK/Weakable.h>
#include <LibWebView/ContentBlockingLog.h>
#include <LibWebView/Export.h>
#include <LibWebView/Forward.h>
#include <LibWebView/TabHostRegistry.h>
#include <LibWebView/TabModel.h>

namespace WebView {

namespace Customization {

class Manager;

}

enum class IsPrivate : u8 {
    No,
    Yes,
};

// The ordinary session lives as long as the application. A private one is owned by its views and content processes,
// and everything else holds it weakly, so nothing outliving them can bring one back.
class WEBVIEW_API BrowsingSession
    : public RefCounted<BrowsingSession>
    , public Weakable<BrowsingSession> {
public:
    static NonnullRefPtr<BrowsingSession> create(IsPrivate);
    ~BrowsingSession();

    IsPrivate is_private() const { return m_is_private; }
    TabModel& tab_model() { return m_tab_model; }
    TabModel const& tab_model() const { return m_tab_model; }
    TabHostRegistry& tab_host_registry() { return m_tab_host_registry; }
    ContentBlockingLog& content_blocking_log() { return m_content_blocking_log; }
    ContentBlockingLog const& content_blocking_log() const { return m_content_blocking_log; }
    u64 content_blocking_log_capture_epoch() const { return m_content_blocking_log_capture_epoch; }
    ErrorOr<void> set_content_blocking_log_enabled(bool);
    ErrorOr<void> clear_content_blocking_log();

    ErrorOr<Customization::Manager*> ensure_customization_manager(ByteString const& profile_data_directory);

    // NB: Null for the ordinary session until Application fills these in during startup.
    OwnPtr<CookieJar> cookie_jar;
    OwnPtr<StorageJar> storage_jar;
    OwnPtr<BlobURLStore> blob_url_store;
    OwnPtr<HSTSStore> hsts_store;
    OwnPtr<FaviconStore> favicon_store;
    OwnPtr<HistoryStore> history_store;
    OwnPtr<SessionStore> session_store;
    OwnPtr<DashboardStore> dashboard_store;

private:
    explicit BrowsingSession(IsPrivate);

    IsPrivate m_is_private { IsPrivate::No };
    TabModel m_tab_model;
    TabHostRegistry m_tab_host_registry;
    ContentBlockingLog m_content_blocking_log;
    u64 m_content_blocking_log_capture_epoch { 1 };
    OwnPtr<Customization::Manager> m_customization_manager;
};

}
