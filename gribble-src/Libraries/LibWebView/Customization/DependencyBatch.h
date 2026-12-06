/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/ByteBuffer.h>
#include <AK/Function.h>
#include <AK/Optional.h>
#include <AK/RefCounted.h>
#include <AK/RefPtr.h>
#include <AK/Vector.h>
#include <AK/WeakPtr.h>
#include <AK/Weakable.h>
#include <AK/kmalloc.h>
#include <LibURL/URL.h>
#include <LibWebView/Customization/DependencyPlan.h>
#include <LibWebView/Export.h>

namespace WebView::Customization {

struct WEBVIEW_API DependencyFetchResponse {
    // URL that actually produced this response. The transport must not follow redirects.
    URL::URL response_url;
    u16 status_code { 0 };
    Optional<URL::URL> redirect_location;
    bool redirect_was_followed { false };
    ByteBuffer body;
};

struct WEBVIEW_API CompletedDependency {
    DependencyKind kind { DependencyKind::Require };
    Optional<String> resource_name;
    URL::URL final_url;
    ByteBuffer body;
};

struct WEBVIEW_API CompletedDependencyBatch {
    Vector<CompletedDependency> dependencies;
};

// Sequential, one-shot coordination around a caller-provided single-hop fetch transport. The
// transport must disable automatic redirects and enforce the supplied response body limit while
// streaming. This class does not perform network requests or verify dependency integrity itself.
class WEBVIEW_API DependencyBatch final : public RefCounted<DependencyBatch>
    , public Weakable<DependencyBatch> {
public:
    AK_ALLOC_WITH_KMALLOC;

    static constexpr size_t maximum_dependencies = 256;
    static constexpr size_t maximum_response_bytes = 8 * 1024 * 1024;
    static constexpr size_t maximum_aggregate_bytes = 16 * 1024 * 1024;
    static constexpr size_t maximum_redirects = 10;

    using FetchCallback = Function<void(Optional<DependencyFetchResponse>)>;
    using Fetcher = Function<void(URL::URL, size_t response_body_limit, FetchCallback)>;
    using Completion = Function<void(Optional<CompletedDependencyBatch>, String error)>;

    static ErrorOr<NonnullRefPtr<DependencyBatch>> create(DependencyPlanResult const&, Fetcher);

    ErrorOr<void> start(Completion);
    void cancel();
    bool is_finished() const { return m_finished; }

private:
    explicit DependencyBatch(Vector<PlannedDependency>, Fetcher);
    void request_next();
    void did_fetch(u64 request_id, Optional<DependencyFetchResponse>);
    void finish_with_error(String);
    void finish_successfully();

    Vector<PlannedDependency> m_plan;
    Fetcher m_fetcher;
    Completion m_completion;
    Vector<CompletedDependency> m_completed;
    size_t m_next_index { 0 };
    size_t m_total_bytes { 0 };
    URL::URL m_current_url;
    Optional<URL::Origin> m_dependency_origin;
    size_t m_redirect_count { 0 };
    u64 m_next_request_id { 1 };
    Optional<u64> m_active_request_id;
    bool m_started { false };
    bool m_finished { false };
};

}
