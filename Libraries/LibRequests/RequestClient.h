/*
 * Copyright (c) 2018-2020, Andreas Kling <andreas@ladybird.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/ByteString.h>
#include <AK/Function.h>
#include <AK/HashMap.h>
#include <AK/Vector.h>
#include <LibCore/AnonymousBuffer.h>
#include <LibCore/ImmutableBytes.h>
#include <LibHTTP/Cache/CacheMode.h>
#include <LibHTTP/Cache/Utilities.h>
#include <LibHTTP/Cookie/IncludeCredentials.h>
#include <LibHTTP/HeaderList.h>
#include <LibHTTP/NetworkIsolationKey.h>
#include <LibIPC/ConnectionToServer.h>
#include <LibRequests/CacheState.h>
#include <LibRequests/CnameObservation.h>
#include <LibRequests/ExportedRequest.h>
#include <LibRequests/RequestTimingInfo.h>
#include <LibRequests/RequestTransferLease.h>
#include <LibRequests/WebSocket.h>
#include <LibWebSocket/WebSocket.h>
#include <LibURL/URL.h>
#include <RequestServer/IsPrivate.h>
#include <RequestServer/RequestClientEndpoint.h>
#include <RequestServer/RequestServerEndpoint.h>

namespace Requests {

class Request;

class RequestClient final
    : public IPC::ConnectionToServer<RequestClientEndpoint, RequestServerEndpoint>
    , public RequestClientEndpoint {
    C_OBJECT_ABSTRACT(RequestClient)

public:
    struct BrowserNavigationMetadata {
        URL::URL url;
        ByteString method;
        Optional<u32> status_code;
        Vector<HTTP::Header> response_headers;
        CacheState cache_state { CacheState::NotCached };
        bool headers_ready { false };
        bool complete { false };
    };
    enum class TransferLease : u8 {
        No,
        Yes,
    };

    enum class CacheMissNotification {
        No,
        Yes,
    };

    using CnameCandidateCallback = Function<void(u64 nonce, Vector<ByteString> canonical_chain, u32 minimum_record_ttl_seconds)>;
    using CnameObservationCallback = Function<void(CnameObservationOutcome, Vector<ByteString> canonical_chain, u32 minimum_record_ttl_seconds)>;

    explicit RequestClient(NonnullOwnPtr<IPC::Transport>);
    // For a client whose ID the process that connected it already knows, so that no round trip is needed.
    RequestClient(NonnullOwnPtr<IPC::Transport>, int client_id);
    virtual ~RequestClient() override;

    // Best-effort index into the resolved address pool.
    RefPtr<Request> start_request(ByteString const& method, URL::URL const&, Optional<HTTP::HeaderList const&> request_headers = {}, ReadonlyBytes request_body = {}, HTTP::CacheMode = HTTP::CacheMode::Default, HTTP::Cookie::IncludeCredentials = HTTP::Cookie::IncludeCredentials::Yes, TransferLease = TransferLease::No, Optional<u32> address_selection_hint = {}, CacheMissNotification = CacheMissNotification::No, u64 originating_page_id = 0, Optional<HTTP::NetworkIsolationKey> = {}, CnameCandidateCallback = {}, CnameObservationCallback = {});
    ErrorOr<RefPtr<Request>> start_browser_navigation(URL::URL const&, Optional<HTTP::HeaderList const&>, HTTP::CacheMode, HTTP::NetworkIsolationKey, HTTP::Cookie::IncludeCredentials, int permitted_client_id, i32 originating_process_id, u64 originating_page_id, bool* rejected_before_start = nullptr);
    ErrorOr<Optional<BrowserNavigationMetadata>> browser_navigation_metadata(u64 original_request_id);
    ErrorOr<bool> seal_browser_navigation(u64 original_request_id, int final_client_id);
    ErrorOr<bool> finish_browser_navigation_as_download(u64 original_request_id);
    ErrorOr<bool> cancel_browser_navigation(u64 original_request_id);
    RefPtr<Request> adopt_request(int source_client_id, u64 source_request_id, TransferLease = TransferLease::No);

    // Moves a response between RequestServers. The request leaves this client on export; the imported one is a new
    // request of the importing client.
    ErrorOr<ExportedRequest> export_request(Request&);
    RefPtr<Request> import_request(ExportedRequest, TransferLease = TransferLease::No);
    bool stop_request(Badge<Request>, Request&);
    void release_request_transfer_lease(Badge<Request>, Request&, RequestTransferLeaseKey);
    void release_request_transfer_lease(RequestTransferLeaseKey);
    void ensure_connection(URL::URL const&, RequestServer::CacheLevel);
    // Dispatches the endpoint event; public for narrow transport contract tests as well as IPC.
    virtual void cname_candidate(u64 request_id, u64 nonce, Vector<ByteString> canonical_chain, u32 minimum_record_ttl_seconds) override;
    virtual void cname_observation(u64 request_id, Requests::CnameObservationOutcome, Vector<ByteString> canonical_chain, u32 minimum_record_ttl_seconds) override;
    virtual void request_transferred(u64 request_id) override;
    int request_server_client_id() const { return m_request_server_client_id; }

    RefPtr<WebSocket> websocket_connect(URL::URL const&, Optional<HTTP::NetworkIsolationKey> const&, ByteString const& origin, Vector<ByteString> const& protocols, Vector<ByteString> const& extensions, HTTP::HeaderList const& request_headers);

    // Stores the data in the HTTP cache, and returns it mapped read-only from the cache's file, or nothing when it wasn't stored.
    ErrorOr<Optional<Core::ImmutableBytes>> store_cache_associated_data(Optional<HTTP::NetworkIsolationKey> const&, URL::URL const&, ByteString const& method, Optional<HTTP::HeaderList const&> request_headers, Optional<u64> vary_key, HTTP::CacheEntryAssociatedData, ReadonlyBytes);
    ErrorOr<Optional<Core::ImmutableBytes>> store_cache_associated_data(Optional<HTTP::NetworkIsolationKey> const&, URL::URL const&, ByteString const& method, Optional<HTTP::HeaderList const&> request_headers, Optional<u64> vary_key, HTTP::CacheEntryAssociatedData, Core::AnonymousBuffer);
    ErrorOr<Optional<Core::AnonymousBuffer>> retrieve_cache_associated_data(Optional<HTTP::NetworkIsolationKey> const&, URL::URL const&, ByteString const& method, Optional<HTTP::HeaderList const&> request_headers, Optional<u64> vary_key, HTTP::CacheEntryAssociatedData);

    Function<void()> on_request_server_died;

private:
    virtual void die() override;

    struct DeferredCnameObservation {
        CnameObservationOutcome outcome { CnameObservationOutcome::Failed };
        Vector<ByteString> canonical_chain;
        u32 minimum_record_ttl_seconds { 0 };
    };

    virtual void request_requires_network(u64 request_id) override;
    virtual void request_started(u64 request_id, IPC::File) override;
    virtual void request_body_file_available(u64 request_id, IPC::File, u64 offset, u64 size) override;
    virtual void request_cached_body_file_available(u64 request_id, IPC::File, u64 offset, u64 size) override;
    virtual void request_finished(u64 request_id, u64, RequestTimingInfo, Optional<NetworkError>) override;
    virtual void headers_became_available(u64 request_id, URL::URL server_request_url, Vector<HTTP::Header>, Optional<u32>, Optional<String>, Optional<IPC::File>, u64 javascript_bytecode_size, Optional<u64>, CacheState, ByteString http_version) override;
    virtual void websocket_connected(u64 websocket_id) override;
    virtual void websocket_received(u64 websocket_id, bool, ByteBuffer) override;
    virtual void websocket_received_shared(u64 websocket_id, bool, Core::AnonymousBuffer) override;
    virtual void websocket_errored(u64 websocket_id, i32) override;
    virtual void websocket_closed(u64 websocket_id, u16, ByteString, bool) override;
    virtual void websocket_ready_state_changed(u64 websocket_id, u32 ready_state) override;
    virtual void websocket_subprotocol(u64 websocket_id, ByteString subprotocol) override;

    HashMap<u64, RefPtr<Request>> m_requests;
    HashMap<u64, bool> m_exports_in_progress;
    HashMap<u64, DeferredCnameObservation> m_deferred_cname_observations;
    u64 m_next_request_id { 0 };
    int m_request_server_client_id { -1 };

    HashMap<u64, NonnullRefPtr<WebSocket>> m_websockets;
    u64 m_next_websocket_id { 0 };
};

}
