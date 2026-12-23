/*
 * Copyright (c) 2018-2020, Andreas Kling <andreas@ladybird.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibCore/EventLoop.h>
#include <LibCore/Promise.h>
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
    for (auto& [id, request] : requests) {
        if (request) {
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

RefPtr<Request> RequestClient::start_request(ByteString const& method, URL::URL const& url, HTTP::Cookie::SameSiteContext same_site_context, Optional<HTTP::HeaderList const&> request_headers, ReadonlyBytes request_body, HTTP::CacheMode cache_mode, HTTP::Cookie::IncludeCredentials include_credentials, TransferLease transfer_lease, Optional<u32> address_selection_hint, CacheMissNotification cache_miss_notification, u64 originating_page_id, Optional<HTTP::NetworkIsolationKey> network_isolation_key, StringView web_request_type, Optional<URL::URL> web_request_document_url, Optional<u64> web_request_document_namespace_id, Optional<u64> web_request_document_local_id, u64 web_request_chain_id, bool allows_http_authentication, Optional<u64> authentication_entry_id)
{
    auto request_id = m_next_request_id++;
    auto headers = request_headers.map([](auto const& headers) { return headers.headers().span(); }).value_or({});

    auto transfer_lease_key = transfer_lease == TransferLease::Yes
        ? Optional<RequestTransferLeaseKey> { { m_request_server_client_id, request_id } }
        : Optional<RequestTransferLeaseKey> {};
    IPCProxy::async_start_request(request_id, method, url, headers, request_body, cache_mode, move(network_isolation_key), include_credentials, transfer_lease_key.has_value(), address_selection_hint, cache_miss_notification == CacheMissNotification::Yes, originating_page_id, same_site_context, web_request_type, move(web_request_document_url), web_request_document_namespace_id, web_request_document_local_id, web_request_chain_id, allows_http_authentication, authentication_entry_id);
    auto request = Request::create_from_id({}, *this, request_id, move(transfer_lease_key));
    m_requests.set(request_id, request);
    return request;
}


ErrorOr<RefPtr<Request>> RequestClient::start_browser_navigation(URL::URL const& url, Optional<HTTP::HeaderList const&> request_headers, HTTP::CacheMode cache_mode, HTTP::NetworkIsolationKey network_isolation_key, HTTP::Cookie::IncludeCredentials include_credentials, HTTP::Cookie::SameSiteContext same_site_context, int permitted_client_id, i32 originating_process_id, u64 originating_page_id, bool* rejected_before_start, bool reload_navigation, Optional<HTTP::Cookie::SameSiteStatus> reloaded_document_same_site_status)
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

    auto response = send_sync_but_allow_failure<Messages::RequestServer::StartBrowserNavigation>(request_id, url, move(headers), cache_mode, move(network_isolation_key), include_credentials, same_site_context, reload_navigation, reloaded_document_same_site_status, permitted_client_id, originating_process_id, originating_page_id);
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


RefPtr<Request> RequestClient::adopt_request(int source_client_id, u64 source_request_id, TransferLease transfer_lease, Optional<int> owner_client_id)
{
    auto request_id = m_next_request_id++;

    auto transfer_lease_key = transfer_lease == TransferLease::Yes
        ? Optional<RequestTransferLeaseKey> { { source_client_id, source_request_id } }
        : Optional<RequestTransferLeaseKey> {};
    IPCProxy::async_adopt_request(source_client_id, source_request_id, request_id, transfer_lease_key.has_value(), owner_client_id);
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

bool RequestClient::stop_request(Badge<Request>, Request& request, StopReason reason)
{
    auto request_id = request.id();
    auto stopped_request = m_requests.take(request_id);
    if (!stopped_request.has_value())
        return false;

    // This is sent asynchronously so that stopping a request whose RequestServer connection has been lost does not
    // crash on a synchronous send to a dead connection.
    async_stop_request(request_id, reason == StopReason::RedirectIsFollowed);
    return true;
}

void RequestClient::release_request_transfer_lease(Badge<Request>, Request& request, RequestTransferLeaseKey transfer_lease)
{
    release_request_transfer_lease(transfer_lease);

    // A request that has finished stays registered only for the sake of its lease — so it goes along with the lease.
    if (request.is_finished()) {
        m_requests.remove(request.id());
    }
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

void RequestClient::resolve_host(ByteString const& host, HostCacheUse cache_use, Function<void(Vector<ByteString>, ByteString)> on_resolved)
{
    async_resolve_host(host, cache_use == HostCacheUse::Only, cache_use == HostCacheUse::Bypass, [on_resolved = move(on_resolved)](auto reply) {
        if (reply.is_error())
            on_resolved({}, {});
        else
            on_resolved(reply.value().take_addresses(), reply.value().take_canonical_name());
    });
}

void RequestClient::probe_host(ByteString const& host, Function<void(Vector<ByteString>, ByteString)> on_resolved)
{
    async_probe_host(host, [on_resolved = move(on_resolved)](auto reply) {
        if (reply.is_error())
            on_resolved({}, {});
        else
            on_resolved(reply.value().take_addresses(), reply.value().take_canonical_name());
    });
}

void RequestClient::look_up_known_hsts_host(String const& host, Function<void(bool is_known)> on_answer)
{
    async_look_up_known_hsts_host(host, [on_answer = move(on_answer)](IPC::ReplyOr<bool> reply) mutable {
        // Report the loss of the server before answering the lookup.
        if (reply.is_error())
            Core::deferred_invoke([on_answer = move(on_answer)] { on_answer(true); });
        else
            on_answer(reply.value());
    });
}

void RequestClient::look_up_authentication_entry(URL::URL const& url, Optional<HTTP::NetworkIsolationKey> const& network_isolation_key, ByteString const& realm, Function<void(Optional<u64> entry_id)> on_answer)
{
    async_look_up_authentication_entry(url, network_isolation_key, realm, [on_answer = move(on_answer)](IPC::ReplyOr<Optional<u64>> reply) {
        on_answer(reply.is_error() ? Optional<u64> {} : reply.value());
    });
}

Function<void()> RequestClient::prompt_for_credentials(URL::URL const& url, Optional<HTTP::NetworkIsolationKey> const& network_isolation_key, ByteString const& realm, u64 page_id, Function<void(Optional<u64> entry_id)> on_complete)
{
    auto prompt_id = m_next_prompt_for_credentials_id++;
    struct Prompt : RefCounted<Prompt> {
        Function<void(Optional<u64>)> complete;
    };
    auto prompt = make_ref_counted<Prompt>();
    prompt->complete = move(on_complete);
    async_prompt_for_credentials(prompt_id, page_id, url, network_isolation_key, realm, [prompt](IPC::ReplyOr<Optional<u64>> reply) {
        if (auto complete = move(prompt->complete))
            complete(reply.is_error() ? Optional<u64> {} : reply.value());
    });
    return [weak_this = make_weak_ptr<RequestClient>(), prompt_id, prompt] {
        if (!prompt->complete)
            return;
        prompt->complete = nullptr;
        if (auto self = weak_this.strong_ref(); self && self->is_open())
            self->async_close_prompt_for_credentials(prompt_id);
    };
}

void RequestClient::store_url_credentials(URL::URL const& url, Optional<HTTP::NetworkIsolationKey> const& network_isolation_key, ByteString const& realm)
{
    if (is_open())
        async_store_url_credentials(url, network_isolation_key, realm);
}

void RequestClient::request_requires_network(u64 request_id)
{
    RefPtr<Request> request = m_requests.get(request_id).value_or(nullptr);
    if (request && request->on_requires_network)
        request->on_requires_network();
}

void RequestClient::request_upload_progress(u64 request_id, u64 bytes_sent)
{
    RefPtr<Request> request = m_requests.get(request_id).value_or(nullptr);
    if (request && request->on_upload_progress)
        request->on_upload_progress(bytes_sent);
}

// NB: RequestServer may send a message for a request that this client already let go of, as when it stops a request
//     while the message is on its way. Only an ID that this client never gave out is worth a warning.
static bool is_unknown_request_id(u64 request_id, u64 next_request_id)
{
    return request_id >= next_request_id;
}

void RequestClient::request_started(u64 request_id, IPC::File response_file)
{
    auto request = m_requests.get(request_id);
    if (!request.has_value()) {
        if (is_unknown_request_id(request_id, m_next_request_id))
            warnln("Received response for non-existent request {}", request_id);
        return;
    }

    request.value()->set_response_pipe({}, move(response_file));
}

void RequestClient::request_body_file_available(u64 request_id, IPC::File response_file, u64 offset, u64 size)
{
    auto request = m_requests.get(request_id);
    if (!request.has_value()) {
        if (is_unknown_request_id(request_id, m_next_request_id))
            warnln("Received response body file for non-existent request {}", request_id);
        return;
    }

    request.value()->set_request_body_file({}, response_file.take_handle(), offset, size);
}

void RequestClient::request_cached_body_file_available(u64 request_id, IPC::File response_file, u64 offset, u64 size)
{
    auto request = m_requests.get(request_id);
    if (!request.has_value()) {
        if (is_unknown_request_id(request_id, m_next_request_id))
            warnln("Received cached response body file for non-existent request {}", request_id);
        return;
    }

    request.value()->set_request_cached_body_file({}, response_file.take_handle(), offset, size);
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
    if (!request->has_transfer_lease()) {
        m_requests.remove(request_id);
    }
}

void RequestClient::headers_became_available(u64 request_id, URL::URL url, Vector<HTTP::Header> response_headers, Optional<u32> status_code, Optional<String> reason_phrase, CacheState cache_state, ByteString http_version, bool redirected_by_extension)
{
    RefPtr<Request> request = m_requests.get(request_id).value_or(nullptr);
    if (request)
        request->did_receive_headers({}, move(url), HTTP::HeaderList::create(move(response_headers)), status_code, reason_phrase, cache_state, move(http_version), redirected_by_extension);
    else if (is_unknown_request_id(request_id, m_next_request_id))
        warnln("Received headers for non-existent request {}", request_id);
}

void RequestClient::request_transferred(u64 request_id)
{
    m_exports_in_progress.remove(request_id);
    auto request = m_requests.take(request_id);
    if (!request.has_value())
        return;

    (*request)->did_transfer({});
}

RefPtr<WebSocket> RequestClient::websocket_connect(URL::URL const& url, Optional<HTTP::NetworkIsolationKey> const& network_isolation_key, ByteString const& origin, Vector<ByteString> const& protocols, Vector<ByteString> const& extensions, HTTP::HeaderList const& request_headers, u64 originating_page_id, HTTP::Cookie::SameSiteContext same_site_context, HTTP::Cookie::IncludeCredentials include_credentials, StringView web_request_type, Optional<URL::URL> web_request_document_url, Optional<u64> web_request_document_namespace_id, Optional<u64> web_request_document_local_id)
{
    auto websocket_id = m_next_websocket_id++;
    IPCProxy::async_websocket_connect(websocket_id, url, network_isolation_key, origin, protocols, extensions, request_headers.headers(), originating_page_id, same_site_context, include_credentials, web_request_type, move(web_request_document_url), web_request_document_namespace_id, web_request_document_local_id);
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

void RequestClient::websocket_transmitted(u64 websocket_id, u64 message_byte_count)
{
    if (auto connection = m_websockets.get(websocket_id); connection.has_value())
        (*connection)->did_transmit({}, message_byte_count);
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
