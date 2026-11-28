/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/ByteBuffer.h>
#include <LibURL/Parser.h>
#include <LibURL/URL.h>
#include <LibWebView/Customization/DependencyBatch.h>

namespace WebView::Customization {

static bool is_safe_http_url(URL::URL const& url)
{
    auto host = url.host();
    return url.scheme().is_one_of("http"sv, "https"sv)
        && !url.includes_credentials()
        && host.has_value()
        && !host->is_empty_host();
}

ErrorOr<NonnullRefPtr<DependencyBatch>> DependencyBatch::create(DependencyPlanResult const& plan, Fetcher fetcher)
{
    if (!plan.valid)
        return Error::from_string_literal("Cannot fetch an invalid dependency plan");
    if (!fetcher)
        return Error::from_string_literal("Dependency fetcher is required");
    if (plan.dependencies.size() > maximum_dependencies)
        return Error::from_string_literal("Dependency count exceeds batch limit");

    Vector<PlannedDependency> owned_plan;
    owned_plan.ensure_capacity(plan.dependencies.size());
    for (size_t index = 0; index < plan.dependencies.size(); ++index) {
        auto const& dependency = plan.dependencies[index];
        auto is_require = dependency.kind == DependencyKind::Require;
        auto is_resource = dependency.kind == DependencyKind::Resource;
        if (dependency.declaration_index != index)
            return Error::from_string_literal("Dependency plan order is invalid");
        if (!is_require && !is_resource)
            return Error::from_string_literal("Dependency plan contains an unknown kind");
        if (!is_safe_http_url(dependency.url))
            return Error::from_string_literal("Dependency URL is not a credential-free HTTP(S) URL");
        if (dependency.url.serialize().bytes_as_string_view().bytes().size() > 8 * 1024)
            return Error::from_string_literal("Dependency URL exceeds batch limit");
        if (dependency.integrity.has_value())
            return Error::from_string_literal("Dependency integrity cannot be verified by this coordinator");
        if (is_resource != dependency.resource_name.has_value())
            return Error::from_string_literal("Dependency resource name does not match its kind");
        if (dependency.resource_name.has_value() && (dependency.resource_name->is_empty() || dependency.resource_name->bytes().size() > 1024))
            return Error::from_string_literal("Dependency resource name is invalid or too large");
        owned_plan.append(dependency);
    }

    return adopt_ref(*new DependencyBatch(move(owned_plan), move(fetcher)));
}

DependencyBatch::DependencyBatch(Vector<PlannedDependency> plan, Fetcher fetcher)
    : m_plan(move(plan))
    , m_fetcher(move(fetcher))
{
    m_completed.ensure_capacity(m_plan.size());
}

ErrorOr<void> DependencyBatch::start(Completion completion)
{
    if (m_started || m_finished)
        return Error::from_string_literal("Dependency batch can only be started once");
    if (!completion)
        return Error::from_string_literal("Dependency batch completion callback is required");

    m_started = true;
    m_completion = move(completion);
    if (m_plan.is_empty()) {
        finish_successfully();
        return {};
    }
    request_next();
    return {};
}

void DependencyBatch::request_next()
{
    if (m_finished || m_active_request_id.has_value())
        return;
    if (m_next_index >= m_plan.size()) {
        finish_successfully();
        return;
    }

    auto request_id = m_next_request_id++;
    m_active_request_id = request_id;
    if (m_current_url.serialize().is_empty()) {
        m_current_url = m_plan[m_next_index].url;
        m_dependency_origin = m_current_url.origin();
        m_redirect_count = 0;
    }
    auto remaining_body_limit = maximum_aggregate_bytes - min(m_total_bytes, maximum_aggregate_bytes);
    auto requested_url = m_current_url;
    auto weak_this = make_weak_ptr();
    m_fetcher(move(requested_url), min(maximum_response_bytes, remaining_body_limit), [weak_this, request_id](Optional<DependencyFetchResponse> response) mutable {
        if (auto batch = weak_this.strong_ref())
            batch->did_fetch(request_id, move(response));
    });
}

void DependencyBatch::did_fetch(u64 request_id, Optional<DependencyFetchResponse> response)
{
    if (m_finished || !m_active_request_id.has_value() || *m_active_request_id != request_id)
        return;

    // Consume the callback before validation or any reentrant completion path. A duplicate callback
    // can no longer publish data or interfere with the next request.
    m_active_request_id.clear();
    if (!response.has_value()) {
        finish_with_error("Dependency fetch failed"_string);
        return;
    }

    auto const& fetched = *response;
    if (fetched.redirect_was_followed || !(fetched.response_url == m_current_url)) {
        finish_with_error("Dependency transport followed a redirect or reported an inconsistent response URL"_string);
        return;
    }
    if (fetched.body.size() > maximum_response_bytes
        || fetched.body.size() > maximum_aggregate_bytes - min(m_total_bytes, maximum_aggregate_bytes)) {
        finish_with_error("Dependency response exceeded a byte limit"_string);
        return;
    }

    auto is_redirect_status = fetched.status_code == 301 || fetched.status_code == 302 || fetched.status_code == 303 || fetched.status_code == 307 || fetched.status_code == 308;
    if (is_redirect_status != fetched.redirect_location.has_value()) {
        finish_with_error("Dependency redirect status and Location do not agree"_string);
        return;
    }

    if (fetched.redirect_location.has_value()) {
        if (!fetched.body.is_empty()) {
            finish_with_error("Dependency redirect response unexpectedly included a body"_string);
            return;
        }
        auto const& redirect = *fetched.redirect_location;
        if (++m_redirect_count > maximum_redirects) {
            finish_with_error("Dependency response exceeded redirect limit"_string);
            return;
        }
        if (!is_safe_http_url(redirect) || !m_dependency_origin.has_value() || !(redirect.origin() == *m_dependency_origin)) {
            finish_with_error("Dependency redirect was unsafe or cross-origin"_string);
            return;
        }
        m_current_url = redirect;
        request_next();
        return;
    }

    if (fetched.status_code < 200 || fetched.status_code >= 300) {
        finish_with_error("Dependency request returned an unsuccessful HTTP status"_string);
        return;
    }

    auto const& dependency = m_plan[m_next_index];
    m_total_bytes += fetched.body.size();
    m_completed.append({
        .kind = dependency.kind,
        .resource_name = dependency.resource_name,
        .final_url = m_current_url,
        .body = fetched.body,
    });
    ++m_next_index;
    m_current_url = {};
    m_redirect_count = 0;
    request_next();
}

void DependencyBatch::cancel()
{
    if (m_finished)
        return;
    m_active_request_id.clear();
    finish_with_error("Dependency batch was cancelled"_string);
}

void DependencyBatch::finish_with_error(String error)
{
    if (m_finished)
        return;
    m_finished = true;
    m_active_request_id.clear();
    m_completed.clear();
    auto completion = move(m_completion);
    if (completion)
        completion({}, move(error));
}

void DependencyBatch::finish_successfully()
{
    if (m_finished)
        return;
    m_finished = true;
    m_active_request_id.clear();
    CompletedDependencyBatch batch { .dependencies = move(m_completed) };
    auto completion = move(m_completion);
    if (completion)
        completion(move(batch), {});
}

}
