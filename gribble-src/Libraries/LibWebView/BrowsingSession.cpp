/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibFetch/Fetch/Engine/FetchExecutor.h>
#include <LibWebView/BlobURLStore.h>
#include <LibWebView/BrowsingSession.h>
#include <LibWebView/CookieJar.h>
#include <LibWebView/FetchController.h>
#include <LibWebView/FileSystemStore.h>
#include <LibWebView/HSTSStore.h>
#include <LibWebView/IndexedDBRegistry.h>
#include <LibWebView/IndexedDBStore.h>
#include <LibWebView/PermissionManager.h>
#include <LibWebView/StorageJar.h>

namespace WebView {

static u64 s_next_id { 1 };

BrowsingSession::BrowsingSession(IsPrivate is_private, u64 session_id)
    : m_id(s_next_id++)
    , m_is_private(is_private)
    , m_session_id(session_id)
    , m_content_blocking_log_action_nonce(AK::generate_random_uuid())
    , m_temporary_dynamic_blocking_rule_nonce(AK::generate_random_uuid())
{
    VERIFY(m_session_id > 0);
}

BrowsingSession::~BrowsingSession()
{
    if (fetch_executor)
        fetch_executor->shutdown();
    IndexedDBRegistry::the().remove_session(m_id);
}

NonnullRefPtr<BrowsingSession> BrowsingSession::create(IsPrivate is_private)
{
    static u64 next_session_id = 0;
    VERIFY(next_session_id < NumericLimits<u64>::max());
    auto session = adopt_ref(*new BrowsingSession(is_private, ++next_session_id));

    if (is_private == IsPrivate::Yes) {
        session->cookie_jar = CookieJar::create(IsPrivate::Yes);
        session->storage_jar = StorageJar::create();
        session->blob_url_store = make<BlobURLStore>();
        if (auto store = FileSystemStore::create_temporary(); store.is_error())
            warnln("Unable to create a file system store for a private session: {}", store.error());
        else
            session->file_system_store = store.release_value();
        session->hsts_store = HSTSStore::create();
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

    auto install_example = [&](StringView uri, auto install) -> ErrorOr<void> {
        auto resource = TRY(Core::Resource::load_from_uri(uri));
        if (!resource->is_file() || resource->data().size() > Customization::Manager::maximum_source_bytes)
            return Error::from_string_literal("Invalid bundled customization resource");
        auto source = TRY(String::from_utf8(resource->data()));
        return ((*m_customization_manager).*install)(source);
    };
    if (auto result = install_example("resource://ladybird/userscripts/youtube-windowed-fullscreen.user.js"sv, &Customization::Manager::install_bundled_youtube_windowed_userscript_once); result.is_error())
        warnln("Unable to install bundled YouTube fullscreen script: {}", result.error());
    if (auto result = install_example("resource://ladybird/userscripts/github-repository-file-list.user.js"sv, &Customization::Manager::install_bundled_github_repository_file_list_userscript_once); result.is_error())
        warnln("Unable to install bundled GitHub repository file list script: {}", result.error());
    if (auto result = install_example("resource://ladybird/userscripts/comic-clankify-everything.user.css"sv, &Customization::Manager::install_bundled_comic_clank_style_once); result.is_error())
        warnln("Unable to install bundled Comic Clankify style: {}", result.error());
    return m_customization_manager.ptr();
}

}
