/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibCore/EventLoop.h>
#include <LibHTTP/Cache/CacheMode.h>
#include <LibHTTP/Cookie/IncludeCredentials.h>
#include <LibRequests/Request.h>
#include <LibRequests/RequestClient.h>
#include <LibWebCommon/Loader/UserAgent.h>
#include <LibWebView/Application.h>
#include <LibWebView/Customization/NetworkFetch.h>
#include <LibWebView/Customization/XhrResponseHeaders.h>

namespace WebView::Customization {

ErrorOr<String> serialize_xhr_response_headers(HTTP::HeaderList const& headers)
{
    size_t serialized_size = 0;
    for (auto const& header : headers.headers()) {
        auto next_size = next_xhr_response_headers_serialized_size(serialized_size, header.name.length(), header.value.length());
        if (!next_size.has_value())
            return Error::from_string_literal("Response headers exceeded the GM XHR size limit");
        serialized_size = *next_size;
    }

    StringBuilder builder(serialized_size);
    for (auto const& header : headers.headers()) {
        builder.append(header.name.to_lowercase());
        builder.append(": "sv);
        builder.append(header.value);
        builder.append("\r\n"sv);
    }
    return builder.to_string_without_validation();
}

bool NetworkFetchResult::is_redirect() const
{
    if (!status.has_value())
        return false;
    switch (*status) {
    case 301:
    case 302:
    case 303:
    case 307:
    case 308:
        return true;
    default:
        return false;
    }
}

NetworkFetch::NetworkFetch(URL::URL url, size_t body_limit, Progress on_progress, Completion on_complete, ResponseHeaders on_response_headers)
    : m_url(move(url))
    , m_body_limit(body_limit)
    , m_on_progress(move(on_progress))
    , m_on_response_headers(move(on_response_headers))
    , m_on_complete(move(on_complete))
{
    m_result.url = m_url;
}

NetworkFetch::~NetworkFetch()
{
    if (m_request && !m_finished) {
        Core::deferred_invoke([request = move(m_request)] {
            request->stop();
        });
    }
}

ErrorOr<NonnullRefPtr<NetworkFetch>> NetworkFetch::start(Request request, Progress on_progress, Completion on_complete, ResponseHeaders on_response_headers)
{
    if (request.url.scheme() != "http"sv && request.url.scheme() != "https"sv)
        return Error::from_string_literal("Only HTTP(S) URLs can be fetched");
    if (!request.url.username().is_empty() || !request.url.password().is_empty())
        return Error::from_string_literal("Credential-bearing URLs are not fetched");

    auto fetch = adopt_ref(*new NetworkFetch(request.url, request.body_limit, move(on_progress), move(on_complete), move(on_response_headers)));
    fetch->m_session = Application::session_for_new_view(request.is_private);
    auto client = TRY(Application::request_server_client(*fetch->m_session));

    if (!request.headers->contains("User-Agent"sv))
        request.headers->set({ "User-Agent"sv, Web::default_user_agent });

    auto credentials = request.include_credentials ? HTTP::Cookie::IncludeCredentials::Yes : HTTP::Cookie::IncludeCredentials::No;
    // NetworkFetch is a browser-owned privileged request service with no document client context. Match the native
    // no-client fetch context explicitly; this does not claim to model the requesting website's SameSite context.
    auto started = client->start_request(request.method, request.url, HTTP::Cookie::SameSiteContext::same_site(), *request.headers, request.body.bytes(), HTTP::CacheMode::NoStore, credentials);
    if (!started)
        return Error::from_string_literal("RequestServer refused the request");
    fetch->m_request = started;

    auto weak = fetch->make_weak_ptr();
    started->set_unbuffered_request_callbacks(
        [weak](NonnullRefPtr<HTTP::HeaderList> headers, Optional<u32> status, Optional<String> const& reason, Requests::CacheState) {
            // The consumer may synchronously cancel this fetch from the headers callback.
            // Keep the fetch (and the callback Function stored on it) alive until dispatch
            // returns; cancellation can otherwise drop the final owner from inside this call.
            auto self = weak.strong_ref();
            if (!self || self->m_finished)
                return;
            self->m_result.headers = move(headers);
            self->m_result.status = status;
            self->m_result.reason_phrase = reason.value_or(String {});
            if (auto length = self->m_result.headers->get("Content-Length"sv); length.has_value())
                self->m_total = length->to_number<u64>();
            if (self->m_on_response_headers)
                self->m_on_response_headers(status, self->m_result.reason_phrase, *self->m_result.headers);
        },
        [weak](Requests::ResponseData data) {
            auto self = weak.strong_ref();
            if (!self || self->m_finished)
                return;
            auto bytes = data.bytes();
            if (self->m_result.body.size() + bytes.size() > self->m_body_limit) {
                self->m_result.body_limit_exceeded = true;
                self->finish("Response body exceeded its size limit"_string);
                return;
            }
            self->m_result.body.append(bytes);
            if (self->m_on_progress)
                self->m_on_progress(self->m_result.body.size(), self->m_total);
        },
        [weak](Core::ImmutableBytes data) {
            auto self = weak.strong_ref();
            if (!self || self->m_finished)
                return;
            if (data.bytes().size() > self->m_body_limit) {
                self->m_result.body_limit_exceeded = true;
                self->finish("Response body exceeded its size limit"_string);
                return;
            }
            self->m_result.body = MUST(ByteBuffer::copy(data.bytes()));
        },
        [weak](u64, Requests::RequestTimingInfo const&, Optional<Requests::NetworkError> network_error) {
            auto self = weak.strong_ref();
            if (!self || self->m_finished)
                return;
            if (network_error.has_value() && !self->m_result.status.has_value()) {
                self->finish(MUST(String::from_utf8(Requests::network_error_to_string(*network_error))));
                return;
            }
            self->finish({});
        });
    return fetch;
}

void NetworkFetch::finish(Optional<String> error)
{
    if (m_finished)
        return;
    m_finished = true;
    m_result.error = move(error);
    auto completion = move(m_on_complete);
    m_on_progress = nullptr;
    m_on_response_headers = nullptr;
    // NB: Never destroy the request from inside its own callback.
    if (m_request) {
        Core::deferred_invoke([request = move(m_request), stop = m_result.error.has_value()] {
            if (stop)
                request->stop();
        });
    }
    if (completion)
        completion(move(m_result));
}

void NetworkFetch::cancel()
{
    if (m_finished)
        return;
    m_finished = true;
    m_on_complete = nullptr;
    m_on_progress = nullptr;
    m_on_response_headers = nullptr;
    if (m_request) {
        Core::deferred_invoke([request = move(m_request)] {
            request->stop();
        });
    }
}

struct SourceFetchState : public RefCounted<SourceFetchState> {
    IsPrivate is_private { IsPrivate::No };
    size_t body_limit { 0 };
    size_t redirects { 0 };
    RefPtr<NetworkFetch> fetch;
    Function<void(ErrorOr<NetworkFetchResult>)> completion;
};

static void fetch_source_hop(NonnullRefPtr<SourceFetchState> state, URL::URL url)
{
    NetworkFetch::Request request;
    request.is_private = state->is_private;
    request.url = url;
    request.body_limit = state->body_limit;
    auto fetch = NetworkFetch::start(move(request), {}, [state, url](NetworkFetchResult result) {
        if (result.error.has_value()) {
            state->completion(Error::from_string_view(result.body_limit_exceeded ? "The downloaded source exceeds its size limit"sv : "The source could not be downloaded"sv));
            return;
        }
        if (result.is_redirect()) {
            auto location = result.headers->get("Location"sv);
            if (!location.has_value() || ++state->redirects > 10) {
                state->completion(Error::from_string_literal("The source download redirected too often or without a location"));
                return;
            }
            auto next = url.complete_url(*location);
            if (!next.has_value() || (next->scheme() != "http"sv && next->scheme() != "https"sv)) {
                state->completion(Error::from_string_literal("The source download redirected to an unsupported URL"));
                return;
            }
            Core::deferred_invoke([state, next = next.release_value()] { fetch_source_hop(state, next); });
            return;
        }
        if (!result.status.has_value() || *result.status < 200 || *result.status >= 300) {
            state->completion(Error::from_string_literal("The source server did not return a successful response"));
            return;
        }
        state->completion(move(result));
    });
    if (fetch.is_error()) {
        state->completion(fetch.release_error());
        return;
    }
    state->fetch = fetch.release_value();
}

void fetch_customization_source(IsPrivate is_private, URL::URL url, size_t body_limit, Function<void(ErrorOr<NetworkFetchResult>)> completion)
{
    auto state = adopt_ref(*new SourceFetchState);
    state->is_private = is_private;
    state->body_limit = body_limit;
    state->completion = [state_ptr = state.ptr(), completion = move(completion)](ErrorOr<NetworkFetchResult> result) mutable {
        (void)state_ptr;
        if (completion)
            completion(move(result));
        completion = nullptr;
    };
    fetch_source_hop(state, move(url));
}

}
