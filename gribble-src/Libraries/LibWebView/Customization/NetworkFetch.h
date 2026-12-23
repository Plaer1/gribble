/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/ByteBuffer.h>
#include <AK/ByteString.h>
#include <AK/Function.h>
#include <AK/NonnullRefPtr.h>
#include <AK/Optional.h>
#include <AK/RefCounted.h>
#include <AK/RefPtr.h>
#include <AK/String.h>
#include <AK/Weakable.h>
#include <LibHTTP/HeaderList.h>
#include <LibRequests/Forward.h>
#include <LibURL/URL.h>
#include <LibWebView/BrowsingSession.h>
#include <LibWebView/Export.h>

namespace WebView::Customization {

struct WEBVIEW_API NetworkFetchResult {
    URL::URL url;
    Optional<u32> status;
    String reason_phrase;
    NonnullRefPtr<HTTP::HeaderList> headers { HTTP::HeaderList::create() };
    ByteBuffer body;
    Optional<String> error;
    bool body_limit_exceeded { false };

    bool is_redirect() const;
};

// One browser-owned HTTP(S) request through RequestServer. RequestServer does not follow redirects,
// so callers see each hop and must apply their own policy before requesting a redirect target.
// The response body limit is enforced while streaming. Completion runs at most once; `cancel()`
// suppresses it. Requests never carry page credentials unless the caller asks for them.
class WEBVIEW_API NetworkFetch final
    : public RefCounted<NetworkFetch>
    , public Weakable<NetworkFetch> {
public:
    AK_ALLOC_WITH_KMALLOC;

    struct Request {
        IsPrivate is_private { IsPrivate::No };
        ByteString method { "GET"sv };
        URL::URL url;
        NonnullRefPtr<HTTP::HeaderList> headers { HTTP::HeaderList::create() };
        ByteBuffer body;
        size_t body_limit { 8 * 1024 * 1024 };
        bool include_credentials { false };
    };

    using Progress = Function<void(u64 loaded, Optional<u64> total)>;
    using ResponseHeaders = Function<void(Optional<u32> status, String const& reason_phrase, HTTP::HeaderList const&)>;
    using Completion = Function<void(NetworkFetchResult)>;

    static ErrorOr<NonnullRefPtr<NetworkFetch>> start(Request, Progress, Completion, ResponseHeaders = {});

    ~NetworkFetch();
    void cancel();

private:
    NetworkFetch(URL::URL, size_t body_limit, Progress, Completion, ResponseHeaders);
    void finish(Optional<String> error);

    URL::URL m_url;
    size_t m_body_limit { 0 };
    Progress m_on_progress;
    ResponseHeaders m_on_response_headers;
    Completion m_on_complete;
    RefPtr<BrowsingSession> m_session;
    RefPtr<Requests::Request> m_request;
    NetworkFetchResult m_result;
    Optional<u64> m_total;
    bool m_finished { false };
};

// Follows up to `maximum_redirects` HTTP(S) redirects for browser-initiated downloads of customization
// source (install, update checks). Each hop is re-checked as credential-free HTTP(S).
WEBVIEW_API void fetch_customization_source(IsPrivate, URL::URL, size_t body_limit, Function<void(ErrorOr<NetworkFetchResult>)>);
WEBVIEW_API ErrorOr<String> serialize_xhr_response_headers(HTTP::HeaderList const&);

}
