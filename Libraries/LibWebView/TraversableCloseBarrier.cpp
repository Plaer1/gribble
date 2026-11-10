/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/NumericLimits.h>
#include <AK/StdLibExtras.h>
#include <LibWebView/TraversableCloseBarrier.h>

namespace WebView {

static bool valid_identity(TraversableCloseBarrier::OperationIdentity const& identity)
{
    return identity.session_incarnation > 0
        && identity.window_id > 0
        && identity.tab_id > 0
        && identity.traversable_id.namespace_id > 0
        && identity.traversable_id.local_id > 0
        && identity.host_generation > 0
        && identity.operation_nonce > 0;
}

ErrorOr<TraversableCloseBarrier> TraversableCloseBarrier::create(OperationIdentity identity, u64 admission_revision, Vector<HostingPage> hosting_pages, u64 now_ms, u64 timeout_ms)
{
    if (!valid_identity(identity) || admission_revision == 0)
        return Error::from_string_literal("Traversable close barrier requires valid browser-owned identity and admission revision");
    if (hosting_pages.is_empty() || hosting_pages.size() > maximum_hosting_pages)
        return Error::from_string_literal("Traversable close barrier hosting page inventory is empty or exceeds its limit");
    if (timeout_ms == 0 || timeout_ms > maximum_timeout_ms || timeout_ms > NumericLimits<u64>::max() - now_ms)
        return Error::from_string_literal("Traversable close barrier timeout is invalid");

    TraversableCloseBarrier barrier(identity, admission_revision, now_ms, now_ms + timeout_ms);
    barrier.m_hosting_pages = move(hosting_pages);

    for (size_t i = 0; i < barrier.m_hosting_pages.size(); ++i) {
        auto const& page = barrier.m_hosting_pages[i];
        if (page.page_id.value() == 0 || page.client_incarnation == 0)
            return Error::from_string_literal("Traversable close barrier page identity is invalid");
        for (size_t previous = 0; previous < i; ++previous) {
            if (barrier.m_hosting_pages[previous].page_id == page.page_id)
                return Error::from_string_literal("Traversable close barrier page inventory contains a duplicate");
        }
        if (!barrier.client_index(page.client_incarnation).has_value())
            barrier.m_expected_clients.append({ .incarnation = page.client_incarnation });
    }

    return barrier;
}

Optional<size_t> TraversableCloseBarrier::client_index(u64 incarnation) const
{
    for (size_t i = 0; i < m_expected_clients.size(); ++i) {
        if (m_expected_clients[i].incarnation == incarnation)
            return i;
    }
    return {};
}

void TraversableCloseBarrier::abort(Failure failure)
{
    if (m_state != State::Waiting)
        return;
    m_state = State::Aborted;
    m_failure = failure;
}

bool TraversableCloseBarrier::observe_time(u64 now_ms)
{
    if (m_state != State::Waiting)
        return false;
    if (now_ms < m_last_observed_time_ms) {
        abort(Failure::ClockMovedBackwards);
        return false;
    }
    m_last_observed_time_ms = now_ms;
    if (now_ms >= m_deadline_ms) {
        abort(Failure::Timeout);
        return false;
    }
    return true;
}

ErrorOr<TraversableCloseBarrier::Result> TraversableCloseBarrier::acknowledge(OperationIdentity const& identity, u64 admission_revision, u64 client_incarnation, u64 now_ms)
{
    if (m_state != State::Waiting)
        return Error::from_string_literal("Traversable close barrier is already terminal");
    if (!observe_time(now_ms))
        return Error::from_string_literal("Traversable close barrier timed out or observed a non-monotonic clock");
    if (identity != m_identity) {
        abort(Failure::StaleOperation);
        return Error::from_string_literal("Traversable close barrier acknowledgement has stale identity");
    }
    if (admission_revision != m_admission_revision) {
        abort(Failure::AdmissionChanged);
        return Error::from_string_literal("Traversable close barrier admission revision changed");
    }
    auto index = client_index(client_incarnation);
    if (!index.has_value()) {
        abort(Failure::UnexpectedClient);
        return Error::from_string_literal("Traversable close barrier acknowledgement came from an unexpected client");
    }
    auto& expected = m_expected_clients[*index];
    if (expected.acknowledged) {
        abort(Failure::DuplicateAcknowledgement);
        return Error::from_string_literal("Traversable close barrier client acknowledged more than once");
    }
    expected.acknowledged = true;
    if (all_of(m_expected_clients, [](auto const& client) { return client.acknowledged; }))
        m_state = State::Complete;
    return result();
}

void TraversableCloseBarrier::observe_admission_revision(u64 current_revision)
{
    if (m_state != State::Waiting)
        return;
    if (current_revision != m_admission_revision)
        abort(Failure::AdmissionChanged);
}

void TraversableCloseBarrier::client_disconnected(u64 client_incarnation)
{
    if (m_state != State::Waiting)
        return;
    if (client_index(client_incarnation).has_value())
        abort(Failure::ClientDisconnected);
}

void TraversableCloseBarrier::check_timeout(u64 now_ms)
{
    (void)observe_time(now_ms);
}

TraversableCloseBarrier::Result TraversableCloseBarrier::result() const
{
    size_t acknowledged_client_count = 0;
    for (auto const& client : m_expected_clients) {
        if (client.acknowledged)
            ++acknowledged_client_count;
    }
    return {
        .state = m_state,
        .failure = m_failure,
        .expected_client_count = m_expected_clients.size(),
        .acknowledged_client_count = acknowledged_client_count,
    };
}

}
