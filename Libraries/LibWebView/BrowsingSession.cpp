/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Format.h>
#include <AK/NumericLimits.h>
#include <LibDatabase/Database.h>
#include <LibWebView/BlobURLStore.h>
#include <LibWebView/BrowsingSession.h>
#include <LibWebView/CookieJar.h>
#include <LibWebView/Customization/Manager.h>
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

ErrorOr<void> BrowsingSession::set_content_blocking_log_enabled(bool enabled)
{
    if (m_content_blocking_log.enabled() == enabled)
        return {};
    if (m_content_blocking_log_capture_epoch == NumericLimits<u64>::max())
        return Error::from_string_literal("Content-blocking log capture epoch exhausted");

    ++m_content_blocking_log_capture_epoch;
    m_content_blocking_log.set_enabled(enabled);
    return {};
}

ErrorOr<void> BrowsingSession::clear_content_blocking_log()
{
    if (m_content_blocking_log_capture_epoch == NumericLimits<u64>::max())
        return Error::from_string_literal("Content-blocking log capture epoch exhausted");

    ++m_content_blocking_log_capture_epoch;
    m_content_blocking_log.clear();
    return {};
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

ErrorOr<Customization::Manager*> BrowsingSession::ensure_customization_manager(ByteString const& profile_data_directory)
{
    if (m_customization_manager)
        return m_customization_manager.ptr();

    auto database = m_is_private == IsPrivate::Yes
        ? TRY(Database::Database::create_memory_backed({ .foreign_keys = Database::Database::ForeignKeys::Yes }))
        : TRY(Database::Database::create(profile_data_directory, "Customization"sv, { .foreign_keys = Database::Database::ForeignKeys::Yes }));
    m_customization_manager = TRY(Customization::Manager::create(move(database)));
    return m_customization_manager.ptr();
}

}
