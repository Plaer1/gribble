/*
 * Copyright (c) 2018-2020, Andreas Kling <andreas@ladybird.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/NumericLimits.h>
#include <AK/ScopeGuard.h>
#include <LibCore/EventLoop.h>
#include <LibCore/Promise.h>
#include <LibCore/System.h>
#include <LibRequests/Request.h>
#include <LibRequests/RequestClient.h>

namespace Requests {

static constexpr size_t max_browser_navigation_headers = 256;
static constexpr size_t max_browser_navigation_header_bytes = 8 * KiB;
static constexpr size_t max_browser_navigation_total_header_bytes = 64 * KiB;

static bool browser_navigation_headers_fit(Optional<HTTP::HeaderList const&> request_headers)
{
    if (!request_headers.has_value())
        return true;
    auto headers = request_headers->headers();
    if (headers.size() > max_browser_navigation_headers)
        return false;

    size_t total = 0;
    for (auto const& header : headers) {
        auto name_size = header.name.length();
        auto value_size = header.value.length();
        if (name_size > max_browser_navigation_header_bytes || value_size > max_browser_navigation_header_bytes - name_size)
            return false;
        auto header_size = name_size + value_size;
        if (header_size > max_browser_navigation_total_header_bytes - total)
            return false;
        total += header_size;
    }
    return true;
}

static Optional<Core::ImmutableBytes> map_cache_associated_data_file(int fd, u64 size)
{
    ArmedScopeGuard close_fd = [fd] {
        (void)Core::System::close(fd);
    };

    if (!AK::is_within_range<size_t>(size)) {
        dbgln("RequestClient: Received cache associated data file outside mappable range");
        return {};
    }

    close_fd.disarm();
    auto payload = Core::ImmutableBytes::map_from_fd_range_and_close(fd, "cache associated data"sv, 0, static_cast<size_t>(size));
    if (payload.is_error()) {
        dbgln("RequestClient: Failed to map cache associated data file: {}", payload.error());
        return {};
    }

    return payload.release_value();
}

RequestClient::RequestClient(NonnullOwnPtr<IPC::Transport> transport)
    : IPC::ConnectionToServer<RequestClientEndpoint, RequestServerEndpoint>(*this, move(transport))
{
    m_request_server_client_id = send_sync<Messages::RequestServer::GetClientId>()->client_id();
}

RequestClient::RequestClient(NonnullOwnPtr<IPC::Transport> transport, int client_id)
    : IPC::ConnectionToServer<RequestClientEndpoint, RequestServerEndpoint>(*this, move(transport))
    , m_request_server_client_id(client_id)
{
}

RequestClient::~RequestClient() = default;

void RequestClient::die()
{
    auto requests = move(m_requests);
    m_requests.clear();
    m_exports_in_progress.clear();
    m_deferred_cname_observations.clear();
    for (auto& [id, request] : requests) {
        if (request) {
            request->did_observe_cname({}, Requests::CnameObservationOutcome::Failed);
            request->did_finish({}, {}, {}, NetworkError::RequestServerDied);
        }
    }

    auto websockets = move(m_websockets);

    m_websockets.clear();

    for (auto& [id, websocket] : websockets) {
        auto ready_state = websocket->ready_state();
        websocket->detach_from_client({});
        websocket->set_ready_state(WebSocket::ReadyState::Closed);

        auto error = ready_state == WebSocket::ReadyState::Connecting
            ? WebSocket::Error::CouldNotEstablishConnection
            : WebSocket::Error::ServerClosedSocket;
        websocket->did_error({}, to_underlying(error));
        websocket->did_close({}, to_underlying(::WebSocket::CloseStatusCode::AbnormalClosure), {}, false);
    }

    if (auto request_server_died_callback = move(on_request_server_died)) {
        Core::deferred_invoke([request_server_died_callback = move(request_server_died_callback)]() mutable {
            request_server_died_callback();
        });
    }
}

RefPtr<Request> RequestClient::start_request(ByteString const& method, URL::URL const& url, Optional<HTTP::HeaderList const&> request_headers, ReadonlyBytes request_body, HTTP::CacheMode cache_mode, HTTP::Cookie::IncludeCredentials include_credentials, TransferLease transfer_lease, Optional<u32> address_selection_hint, CacheMissNotification cache_miss_notification, u64 originating_page_id, Optional<HTTP::NetworkIsolationKey> network_isolation_key, CnameCandidateCallback cname_candidate, CnameObservationCallback cname_observation)
{
    auto request_id = m_next_request_id++;
    auto headers = request_headers.map([](auto const& headers) { return headers.headers().span(); }).value_or({});

    auto transfer_lease_key = transfer_lease == TransferLease::Yes
        ? Optional<RequestTransferLeaseKey> { { m_request_server_client_id, request_id } }
        : Optional<RequestTransferLeaseKey> {};
    auto create_transfer_lease = transfer_lease_key.has_value();
    auto request = Request::create_from_id({}, *this, request_id, move(transfer_lease_key));
    request->on_cname_candidate = move(cname_candidate);
    request->on_cname_observation = move(cname_observation);
    m_requests.set(request_id, request);
    IPCProxy::async_start_request(request_id, method, url, headers, request_body, cache_mode, move(network_isolation_key), include_credentials, create_transfer_lease, address_selection_hint, cache_miss_notification == CacheMissNotification::Yes, !!request->on_cname_candidate || !!request->on_cname_observation, !!request->on_cname_observation, Core::System::getpid(), originating_page_id);
    return request;
}

ErrorOr<RefPtr<Request>> RequestClient::start_browser_navigation(URL::URL const& url, Optional<HTTP::HeaderList const&> request_headers, HTTP::CacheMode cache_mode, HTTP::NetworkIsolationKey network_isolation_key, HTTP::Cookie::IncludeCredentials include_credentials, int permitted_client_id, i32 originating_process_id, u64 originating_page_id, bool* rejected_before_start)
{
    if (rejected_before_start)
        *rejected_before_start = false;

    if (m_next_request_id == NumericLimits<u64>::max())
        return Error::from_string_literal("RequestClient request ID space exhausted");
    if (!browser_navigation_headers_fit(request_headers))
        return Error::from_string_literal("Browser navigation request headers exceed their bound");

    auto request_id = m_next_request_id++;
    // Only allocate the synchronous IPC payload after checking every field and the aggregate envelope above.
    Vector<HTTP::Header> headers;
    if (request_headers.has_value())
        headers = request_headers->headers();
    auto transfer_lease_key = RequestTransferLeaseKey { m_request_server_client_id, request_id };
    auto request = Request::create_from_id({}, *this, request_id, transfer_lease_key);
    request->set_body_delivery_paused(true);
    m_requests.set(request_id, request);

    auto response = send_sync_but_allow_failure<Messages::RequestServer::StartBrowserNavigation>(request_id, url, move(headers), cache_mode, move(network_isolation_key), include_credentials, permitted_client_id, originating_process_id, originating_page_id);
    if (!response) {
        // A synchronous wait can close the connection and drain the local map before returning.
        m_requests.remove(request_id);
        return Error::from_string_literal("RequestServer refused browser navigation admission");
    }
    if (!response->accepted()) {
        m_requests.remove(request_id);
        if (rejected_before_start)
            *rejected_before_start = true;
        return Error::from_string_literal("RequestServer rejected browser navigation admission");
    }
    return request;
}

ErrorOr<Optional<RequestClient::BrowserNavigationMetadata>> RequestClient::browser_navigation_metadata(u64 original_request_id)
{
    auto response = send_sync_but_allow_failure<Messages::RequestServer::BrowserNavigationMetadata>(original_request_id);
    if (!response)
        return Error::from_string_literal("RequestServer metadata query failed");
    if (!response->found())
        return Optional<BrowserNavigationMetadata> {};
    if (!response->metadata_available() || !response->url().has_value() || !response->method().has_value())
        return Error::from_string_literal("Browser navigation metadata exceeds its response bound");

    auto cache_state = response->cache_state();
    if (cache_state != CacheState::NotCached && cache_state != CacheState::Local && cache_state != CacheState::Validated)
        return Error::from_string_literal("RequestServer returned an invalid browser navigation cache state");

    return Optional<BrowserNavigationMetadata> { BrowserNavigationMetadata {
        .url = *response->url(),
        .method = *response->method(),
        .status_code = response->status_code(),
        .response_headers = response->response_headers(),
        .cache_state = cache_state,
        .headers_ready = response->headers_ready(),
        .complete = response->complete(),
    } };
}

ErrorOr<bool> RequestClient::cancel_browser_navigation(u64 original_request_id)
{
    auto response = send_sync_but_allow_failure<Messages::RequestServer::CancelBrowserNavigation>(original_request_id);
    if (!response)
        return Error::from_string_literal("RequestServer cancellation failed");
    return response->canceled();
}

ErrorOr<bool> RequestClient::seal_browser_navigation(u64 original_request_id, int final_client_id)
{
    auto response = send_sync_but_allow_failure<Messages::RequestServer::SealBrowserNavigation>(original_request_id, final_client_id);
    if (!response)
        return Error::from_string_literal("RequestServer final-consumer seal failed");
    return response->sealed();
}

ErrorOr<bool> RequestClient::finish_browser_navigation_as_download(u64 original_request_id)
{
    auto response = send_sync_but_allow_failure<Messages::RequestServer::FinishBrowserNavigationAsDownload>(original_request_id);
    if (!response)
        return Error::from_string_literal("RequestServer download handoff failed");
    return response->finished();
}

void RequestClient::cname_candidate(u64 request_id, u64 nonce, Vector<ByteString> canonical_chain, u32 minimum_record_ttl_seconds)
{
    // Pin the Request across the callback: it may stop itself, which removes it
    // from m_requests while its callback is still executing.
    RefPtr<Request> request = m_requests.get(request_id).value_or(nullptr);
    if (!request || !request->on_cname_candidate) {
        // Observation-only callers do not need to hold the network request while they inspect
        // metadata. Acknowledge immediately; the server then emits the terminal Candidate event.
        if (request)
            request->acknowledge_cname_candidate(nonce);
        return;
    }
    request->on_cname_candidate(nonce, move(canonical_chain), minimum_record_ttl_seconds);
}

void RequestClient::cname_observation(u64 request_id, Requests::CnameObservationOutcome outcome, Vector<ByteString> canonical_chain, u32 minimum_record_ttl_seconds)
{
    if (!is_valid_cname_observation_outcome(outcome)) {
        outcome = Requests::CnameObservationOutcome::Failed;
        canonical_chain.clear();
        minimum_record_ttl_seconds = 0;
    }

    // A synchronous export may pump IPC while it waits for its response. Defer any
    // terminal observation until request_transferred takes the request out of the map,
    // so a reentrant observer cannot stop the response that is being exported.
    if (m_exports_in_progress.contains(request_id)) {
        if (!m_deferred_cname_observations.contains(request_id)) {
            m_deferred_cname_observations.set(request_id, DeferredCnameObservation {
                .outcome = outcome,
                .canonical_chain = move(canonical_chain),
                .minimum_record_ttl_seconds = minimum_record_ttl_seconds,
            });
        }
        return;
    }

    RefPtr<Request> request = m_requests.get(request_id).value_or(nullptr);
    if (!request)
        return;
    request->did_observe_cname({}, outcome, move(canonical_chain), minimum_record_ttl_seconds);
}

RefPtr<Request> RequestClient::adopt_request(int source_client_id, u64 source_request_id, TransferLease transfer_lease)
{
    auto request_id = m_next_request_id++;

    auto transfer_lease_key = transfer_lease == TransferLease::Yes
        ? Optional<RequestTransferLeaseKey> { { source_client_id, source_request_id } }
        : Optional<RequestTransferLeaseKey> {};
    IPCProxy::async_adopt_request(source_client_id, source_request_id, request_id, transfer_lease_key.has_value());
    auto request = Request::create_from_id({}, *this, request_id, move(transfer_lease_key));
    m_requests.set(request_id, request);
    return request;
}

ErrorOr<ExportedRequest> RequestClient::export_request(Request& request)
{
    auto request_id = request.id();
    if (m_requests.contains(request_id))
        m_exports_in_progress.set(request_id, true);

    auto exported = IPCProxy::export_request(request.id());
    if (!exported.has_value()) {
        m_exports_in_progress.remove(request_id);
        auto deferred_observation = m_deferred_cname_observations.take(request_id);
        if (deferred_observation.has_value()) {
            if (auto local_request = m_requests.get(request_id); local_request.has_value())
                (*local_request)->did_observe_cname({}, deferred_observation->outcome, move(deferred_observation->canonical_chain), deferred_observation->minimum_record_ttl_seconds);
        }
        return Error::from_string_literal("RequestServer refused to export the request");
    }
    return exported.release_value();
}

RefPtr<Request> RequestClient::import_request(ExportedRequest exported, TransferLease transfer_lease)
{
    auto request_id = m_next_request_id++;

    auto transfer_lease_key = transfer_lease == TransferLease::Yes
        ? Optional<RequestTransferLeaseKey> { { m_request_server_client_id, request_id } }
        : Optional<RequestTransferLeaseKey> {};
    IPCProxy::async_import_request(request_id, move(exported), transfer_lease_key.has_value());
    auto request = Request::create_from_id({}, *this, request_id, move(transfer_lease_key));
    m_requests.set(request_id, request);
    return request;
}

ErrorOr<Optional<Core::ImmutableBytes>> RequestClient::store_cache_associated_data(Optional<HTTP::NetworkIsolationKey> const& network_isolation_key, URL::URL const& url, ByteString const& method, Optional<HTTP::HeaderList const&> request_headers, Optional<u64> vary_key, HTTP::CacheEntryAssociatedData associated_data, ReadonlyBytes data)
{
    auto buffer = TRY(Core::AnonymousBuffer::create_with_size(data.size()));
    memcpy(buffer.data<void>(), data.data(), data.size());
    return store_cache_associated_data(network_isolation_key, url, method, request_headers, vary_key, associated_data, move(buffer));
}

ErrorOr<Optional<Core::ImmutableBytes>> RequestClient::store_cache_associated_data(Optional<HTTP::NetworkIsolationKey> const& network_isolation_key, URL::URL const& url, ByteString const& method, Optional<HTTP::HeaderList const&> request_headers, Optional<u64> vary_key, HTTP::CacheEntryAssociatedData associated_data, Core::AnonymousBuffer data)
{
    auto headers = request_headers.map([](auto const& headers) { return headers.headers(); }).value_or({});
    auto response = IPCProxy::store_cache_associated_data(network_isolation_key, url, method, headers, vary_key, associated_data, move(data));
    if (!response.file().has_value())
        return Optional<Core::ImmutableBytes> {};
    return map_cache_associated_data_file(response.take_file()->take_fd(), response.size());
}

ErrorOr<Optional<Core::AnonymousBuffer>> RequestClient::retrieve_cache_associated_data(Optional<HTTP::NetworkIsolationKey> const& network_isolation_key, URL::URL const& url, ByteString const& method, Optional<HTTP::HeaderList const&> request_headers, Optional<u64> vary_key, HTTP::CacheEntryAssociatedData associated_data)
{
    auto headers = request_headers.map([](auto const& headers) { return headers.headers(); }).value_or({});
    return IPCProxy::retrieve_cache_associated_data(network_isolation_key, url, method, headers, vary_key, associated_data);
}

bool RequestClient::stop_request(Badge<Request>, Request& request)
{
    auto stopped_request = m_requests.take(request.id());
    if (!stopped_request.has_value())
        return false;

    // This is sent asynchronously so that stopping a request whose RequestServer connection has been lost does not
    // crash on a synchronous send to a dead connection.
    async_stop_request(request.id());
    return true;
}

void RequestClient::release_request_transfer_lease(Badge<Request>, Request& request, RequestTransferLeaseKey transfer_lease)
{
    release_request_transfer_lease(transfer_lease);

    // A request that has finished stays registered only for the sake of its lease — so it goes along with the lease.
    if (request.is_finished())
        m_requests.remove(request.id());
}

void RequestClient::release_request_transfer_lease(RequestTransferLeaseKey transfer_lease)
{
    async_release_request_transfer_lease(transfer_lease.source_client_id, transfer_lease.source_request_id);
}

void RequestClient::ensure_connection(URL::URL const& url, RequestServer::CacheLevel cache_level)
{
    auto request_id = m_next_request_id++;
    async_ensure_connection(request_id, url, cache_level);
}

void RequestClient::request_requires_network(u64 request_id)
{
    if (auto request = m_requests.get(request_id); request.has_value()) {
        if ((*request)->on_requires_network)
            (*request)->on_requires_network();
    }
}

void RequestClient::request_started(u64 request_id, IPC::File response_file)
{
    auto request = m_requests.get(request_id);
    if (!request.has_value()) {
        warnln("Received response for non-existent request {}", request_id);
        return;
    }

    auto response_fd = response_file.take_fd();
    request.value()->set_request_fd({}, response_fd);
}

void RequestClient::request_body_file_available(u64 request_id, IPC::File response_file, u64 offset, u64 size)
{
    auto request = m_requests.get(request_id);
    if (!request.has_value()) {
        warnln("Received response body file for non-existent request {}", request_id);
        return;
    }

    auto response_fd = response_file.take_fd();
    request.value()->set_request_body_file({}, response_fd, offset, size);
}

void RequestClient::request_cached_body_file_available(u64 request_id, IPC::File response_file, u64 offset, u64 size)
{
    auto request = m_requests.get(request_id);
    if (!request.has_value()) {
        warnln("Received cached response body file for non-existent request {}", request_id);
        return;
    }

    auto response_fd = response_file.take_fd();
    request.value()->set_request_cached_body_file({}, response_fd, offset, size);
}

void RequestClient::request_finished(u64 request_id, u64 total_size, RequestTimingInfo timing_info, Optional<NetworkError> network_error)
{
    RefPtr<Request> request = m_requests.get(request_id).value_or(nullptr);
    if (!request)
        return;

    request->did_finish({}, total_size, timing_info, network_error);

    // A leased request stays registered after it finishes — just as RequestServer keeps a leased request alive after
    // completion: Another client may still adopt it — and the request_transferred that follows has to find the request
    // here to tear it down. It's unregistered when it's transferred, when its lease is released, or when it's stopped.
    // Gecko and WebKit work the same way: The process a navigation response is taken away from keeps its state for the
    // request until the one notification telling it to let go — and nothing tears it down before that notification.
    if (!request->has_transfer_lease())
        m_requests.remove(request_id);
}

void RequestClient::headers_became_available(u64 request_id, URL::URL server_request_url, Vector<HTTP::Header> response_headers, Optional<u32> status_code, Optional<String> reason_phrase, Optional<IPC::File> javascript_bytecode_file, u64 javascript_bytecode_size, Optional<u64> javascript_bytecode_cache_vary_key, CacheState cache_state, ByteString http_version)
{
    Optional<Core::ImmutableBytes> javascript_bytecode;
    if (javascript_bytecode_file.has_value())
        javascript_bytecode = map_cache_associated_data_file(javascript_bytecode_file->take_fd(), javascript_bytecode_size);

    RefPtr<Request> request = m_requests.get(request_id).value_or(nullptr);
    if (request)
        request->did_receive_headers({}, move(server_request_url), HTTP::HeaderList::create(move(response_headers)), status_code, reason_phrase, move(javascript_bytecode), javascript_bytecode_cache_vary_key, cache_state, move(http_version));
    else
        warnln("Received headers for non-existent request {}", request_id);
}

void RequestClient::request_transferred(u64 request_id)
{
    m_exports_in_progress.remove(request_id);
    auto deferred_observation = m_deferred_cname_observations.take(request_id);
    auto request = m_requests.take(request_id);
    if (!request.has_value())
        return;

    if (deferred_observation.has_value()) {
        (*request)->did_observe_cname({}, deferred_observation->outcome, move(deferred_observation->canonical_chain), deferred_observation->minimum_record_ttl_seconds);
    } else {
        (*request)->did_observe_cname({}, Requests::CnameObservationOutcome::Transferred);
    }
    (*request)->did_transfer({});
}

RefPtr<WebSocket> RequestClient::websocket_connect(URL::URL const& url, Optional<HTTP::NetworkIsolationKey> const& network_isolation_key, ByteString const& origin, Vector<ByteString> const& protocols, Vector<ByteString> const& extensions, HTTP::HeaderList const& request_headers)
{
    auto websocket_id = m_next_websocket_id++;
    IPCProxy::async_websocket_connect(websocket_id, url, network_isolation_key, origin, protocols, extensions, request_headers.headers());
    auto connection = WebSocket::create_from_id({}, *this, websocket_id);
    m_websockets.set(websocket_id, connection);
    return connection;
}

void RequestClient::websocket_connected(u64 websocket_id)
{
    if (auto connection = m_websockets.get(websocket_id); connection.has_value())
        (*connection)->did_open({});
}

void RequestClient::websocket_received(u64 websocket_id, bool is_text, ByteBuffer data)
{
    if (auto connection = m_websockets.get(websocket_id); connection.has_value())
        (*connection)->did_receive({}, move(data), is_text);
}

void RequestClient::websocket_received_shared(u64 websocket_id, bool is_text, Core::AnonymousBuffer data)
{
    auto connection = m_websockets.get(websocket_id);
    if (!connection.has_value())
        return;

    auto byte_buffer_or_error = ByteBuffer::copy(data.bytes());
    if (byte_buffer_or_error.is_error()) {
        // NB: A WebSocket can't skip a message — so, the connection closes with 1009 (message too big) instead. And the
        // Closing state keeps the messages that are already on their way here from reaching the page.
        dbgln("websocket_received_shared: failed to copy {} bytes from shared buffer: {}", data.size(), byte_buffer_or_error.error());
        (*connection)->set_ready_state(WebSocket::ReadyState::Closing);
        (*connection)->did_error({}, to_underlying(WebSocket::Error::ServerClosedSocket));
        (*connection)->close(1009, "Message too big");
        return;
    }
    (*connection)->did_receive({}, byte_buffer_or_error.release_value(), is_text);
}

void RequestClient::websocket_errored(u64 websocket_id, i32 message)
{
    if (auto connection = m_websockets.get(websocket_id); connection.has_value())
        (*connection)->did_error({}, message);
}

void RequestClient::websocket_closed(u64 websocket_id, u16 code, ByteString reason, bool clean)
{
    if (auto connection = m_websockets.take(websocket_id); connection.has_value()) {
        (*connection)->set_ready_state(WebSocket::ReadyState::Closed);
        (*connection)->did_close({}, code, move(reason), clean);
    }
}

void RequestClient::websocket_ready_state_changed(u64 websocket_id, u32 ready_state)
{
    VERIFY(ready_state <= static_cast<u32>(WebSocket::ReadyState::Closed));

    if (auto connection = m_websockets.get(websocket_id); connection.has_value())
        (*connection)->set_ready_state(static_cast<WebSocket::ReadyState>(ready_state));
}

void RequestClient::websocket_subprotocol(u64 websocket_id, ByteString subprotocol)
{
    if (auto connection = m_websockets.get(websocket_id); connection.has_value()) {
        (*connection)->set_subprotocol_in_use(move(subprotocol));
    }
}

}
