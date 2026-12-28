/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/ByteString.h>
#include <AK/NonnullOwnPtr.h>
#include <AK/Optional.h>
#include <AK/RefPtr.h>
#include <AK/String.h>
#include <AK/StringView.h>
#include <AK/Types.h>
#include <AK/Time.h>
#include <AK/Vector.h>
#include <LibDatabase/Forward.h>
#include <LibHTTP/Cookie/Cookie.h>
#include <LibHTTP/Cookie/IncludeCredentials.h>
#include <LibHTTP/Header.h>
#include <LibWebView/DownloadRequestContext.h>
#include <LibWebView/Export.h>
#include <LibURL/URL.h>

namespace WebView {

struct WEBVIEW_API ManagedDownloadRequestContext {
    Vector<HTTP::Header> headers;
    Optional<URL::URL> referrer {};
    HTTP::Cookie::IncludeCredentials include_credentials { HTTP::Cookie::IncludeCredentials::Yes };
    // Retry cap is per range segment; the delay is the initial exponential-backoff base.
    u8 maximum_retries { 5 };
    u32 retry_delay_ms { 0 };
    Optional<DownloadRequestContext::Saved> network_context {};
};

struct DownloadSegmentRecord {
    u64 start_offset { 0 };
    u64 end_offset { 0 };
    u64 next_offset { 0 };
};

struct WEBVIEW_API DownloadRecord {
    i64 id { 0 };

    String url;
    String display_url;

    ByteString destination;
    ByteString temporary_destination;
    i64 total_size { 0 };
    Optional<String> etag;
    Optional<String> last_modified;
    Vector<DownloadSegmentRecord> segments;
    UnixDateTime created_time;

    bool can_restart_from_zero { false };
    // Whether the user chose to replace a file at the destination.
    bool may_replace_destination { false };
    Optional<ManagedDownloadRequestContext> request_context {};
    HTTP::Cookie::SameSiteContext same_site_context { HTTP::Cookie::SameSiteContext::same_site() };
};

WEBVIEW_API ErrorOr<String> serialize_download_request_context(ManagedDownloadRequestContext const&);
WEBVIEW_API ErrorOr<ManagedDownloadRequestContext> parse_download_request_context(StringView);

struct FinishedDownloadRecord {
    i64 id;
    String url;
    String destination;
    String status;
    i64 downloaded_size;
    Optional<i64> total_size;
    Optional<String> error;
    UnixDateTime created_time;
};

class WEBVIEW_API DownloadStore {
    AK_MAKE_NONCOPYABLE(DownloadStore);
    AK_MAKE_NONMOVABLE(DownloadStore);

public:
    AK_ALLOC_WITH_KMALLOC;

    static ErrorOr<Database::MigrationOutcome> migrate_schema(Database::Database&, Database::MigrationMode = Database::MigrationMode::Apply);

    static ErrorOr<NonnullOwnPtr<DownloadStore>> create(Database::Database&);

    static NonnullOwnPtr<DownloadStore> create_disabled();

    ~DownloadStore();

    void save_download(DownloadRecord const&, UnixDateTime updated_at = UnixDateTime::now());
    void save_finished_download(FinishedDownloadRecord const&);
    Vector<FinishedDownloadRecord> finished_downloads();
    void remove_download(i64 id);
    Vector<DownloadRecord> resumable_downloads();

    i64 maximum_download_id();

private:
    struct Statements {
        Database::StatementID upsert_download { 0 };
        Database::StatementID save_finished { 0 };
        Database::StatementID list_finished { 0 };
        Database::StatementID delete_finished { 0 };
        Database::StatementID delete_download { 0 };
        Database::StatementID list_downloads { 0 };
        Database::StatementID maximum_download_id { 0 };
    };

    DownloadStore() = default;
    DownloadStore(Database::Database&, Statements&&);

    RefPtr<Database::Database> m_database;
    Statements m_statements;
};

}
