/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Format.h>
#include <LibWebView/BlobURLStore.h>
#include <LibWebView/BrowsingSession.h>
#include <LibWebView/CookieJar.h>
#include <LibWebView/DashboardStore.h>
#include <LibWebView/FaviconStore.h>
#include <LibWebView/HSTSStore.h>
#include <LibWebView/HistoryStore.h>
#include <LibWebView/SessionStore.h>
#include <LibWebView/StorageJar.h>
#include <LibWebView/TabHostRegistry.h>

namespace WebView {

BrowsingSession::BrowsingSession(IsPrivate is_private)
    : m_is_private(is_private)
    , m_tab_host_registry(m_tab_model)
{
    m_tab_model.set_change_callback([this](TabModelDelta const& delta) {
        auto result = m_tab_host_registry.reconcile(delta);
        if (result.is_error())
            warnln("Unable to reconcile tab hosts after a model change: {}", result.error());
    });
}

BrowsingSession::~BrowsingSession()
{
    m_tab_model.set_change_callback({});
}

NonnullRefPtr<BrowsingSession> BrowsingSession::create(IsPrivate is_private)
{
    auto session = adopt_ref(*new BrowsingSession(is_private));

    if (is_private == IsPrivate::Yes) {
        session->cookie_jar = CookieJar::create(IsPrivate::Yes);
        session->storage_jar = StorageJar::create();
        session->blob_url_store = make<BlobURLStore>();
        session->hsts_store = HSTSStore::create();
        session->favicon_store = FaviconStore::create();
        session->history_store = HistoryStore::create_disabled();
        session->session_store = SessionStore::create();
    }

    return session;
}

}
