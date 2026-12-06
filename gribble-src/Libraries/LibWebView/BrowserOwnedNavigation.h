/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Function.h>
#include <AK/LexicalPath.h>
#include <AK/Optional.h>
#include <AK/RefCounted.h>
#include <AK/RefPtr.h>
#include <AK/String.h>
#include <AK/Types.h>
#include <AK/Vector.h>
#include <AK/Weakable.h>
#include <LibHTTP/Header.h>
#include <LibHTTP/HeaderList.h>
#include <LibRequests/CacheState.h>
#include <LibRequests/Request.h>
#include <LibWebCommon/HTML/NavigationPopulationRequest.h>
#include <LibWebCommon/Loader/BrowserNavigationRequest.h>
#include <LibWebView/BrowsingSession.h>
#include <LibWebView/Export.h>
#include <LibWebView/FileDownloader.h>
#include <LibWebView/RequestServerManager.h>

namespace WebView {

// Owns one browser-initiated, bounded GET and its exact RequestServer lease. This object carries no page/session
// authority by itself; the UI caller must bind it to the current native navigation before using it.
class WEBVIEW_API BrowserOwnedNavigation final
    : public RefCounted<BrowserOwnedNavigation>
    , public Weakable<BrowserOwnedNavigation> {
    AK_ALLOC_WITH_KMALLOC;

public:
    enum class NetworkDisposition : u8 {
        Declined = 0,
        Issued = 1,
        Failed = 2,
    };

    struct NetworkResult {
        NetworkDisposition disposition { NetworkDisposition::Declined };
        int request_server_client_id { -1 };
        u64 request_server_request_id { 0 };
    };

    static ErrorOr<NonnullRefPtr<BrowserOwnedNavigation>> create(BrowsingSession&, Web::Loader::BrowserNavigationRequest);

    ~BrowserOwnedNavigation();

    NetworkResult request_network(RequestServerInstance&, int permitted_consumer_client_id, i32 native_process_id, u64 native_page_id, StringView fingerprint);
    bool decline_before_start();
    bool is_declined() const;
    ErrorOr<void> normalize_issued_response();
    void observe_native_request(RequestServerInstance&, Requests::Request&, Web::Loader::BrowserNavigationRequest const&);
    bool confirm_native_response(Requests::Request const&, URL::URL const& response_url, u16 response_status);
    void record_native_prefix(ReadonlyBytes);
    void acquire_response_body(Function<void(bool)> completion);
    ErrorOr<bool> seal_for_final_consumer(RequestServerInstance&, int final_client_id);
    ErrorOr<u64> adopt_as_download(LexicalPath destination, FileDownloader::ResponseFinished = {});
    void cancel();

    Web::Loader::BrowserNavigationRequest const& request_data() const { return m_request_data; }
    String const& request_fingerprint() const { return m_request_fingerprint; }
    RefPtr<RequestServerInstance> const& request_server() const { return m_request_server; }
    Optional<u64> original_request_id() const { return m_original_request_id; }
    RefPtr<Requests::Request> response_request() const { return m_response_request; }
    RefPtr<HTTP::HeaderList> response_headers() const { return m_response_headers; }
    Optional<String> const& response_reason_phrase() const { return m_response_reason_phrase; }
    ReadonlyBytes native_prefix() const { return { m_native_prefix.data(), m_native_prefix.size() }; }
    bool has_owned_response() const;
    bool has_successful_http_response() const;
    bool is_file_backed() const { return m_is_file_backed; }

private:
    enum class State : u8 {
        Pending,
        Admitting,
        Declined,
        Issued,
        Classifying,
        Normalizing,
        Normalized,
        Capturing,
        Ready,
        Sealing,
        Sealed,
        Downloading,
        Downloaded,
        Canceled,
        Failed,
    };

    BrowserOwnedNavigation(BrowsingSession&, Web::Loader::BrowserNavigationRequest, String request_fingerprint);

    void set_capture_callbacks(Requests::Request&);
    void defer_capture_completion(bool succeeded);
    void complete_capture(u64 generation, bool succeeded);
    void mark_capture_ready();
    void fail_capture();
    void cancel_original_request();
    void defer_terminal_cleanup();
    void defer_cancel_from_destructor();

    WeakPtr<BrowsingSession> m_source_session;
    Web::Loader::BrowserNavigationRequest m_request_data;
    String m_request_fingerprint;
    State m_state { State::Pending };

    RefPtr<RequestServerInstance> m_request_server;
    Optional<int> m_permitted_consumer_client_id;
    Optional<i32> m_native_process_id;
    Optional<u64> m_native_page_id;
    Optional<u64> m_original_request_id;
    RefPtr<Requests::Request> m_issuer_request;
    RefPtr<Requests::Request> m_response_request;

    Optional<URL::URL> m_response_url;
    Optional<u32> m_response_status_code;
    Optional<String> m_response_reason_phrase;
    Vector<HTTP::Header> m_response_header_values;
    Requests::CacheState m_response_cache_state { Requests::CacheState::NotCached };
    RefPtr<HTTP::HeaderList> m_response_headers;

    Vector<u8> m_native_prefix;
    bool m_is_file_backed { false };
    bool m_native_fetch { false };
    Function<void(bool)> m_completion;
    u64 m_completion_generation { 0 };
    bool m_completion_scheduled { false };
    bool m_terminal_cleanup_scheduled { false };
};

}
