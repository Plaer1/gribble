/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/NumericLimits.h>
#include <LibWebView/StorageWriteBarrier.h>

namespace WebView {

ErrorOr<StorageWriteBarrier> StorageWriteBarrier::create(u64 operation_nonce, Vector<u64> expected_clients, u64 now_ms, u64 timeout_ms)
{
    if (operation_nonce == 0)
        return Error::from_string_literal("Storage write barrier nonce must be nonzero");
    if (expected_clients.is_empty() || expected_clients.size() > maximum_clients)
        return Error::from_string_literal("Storage write barrier client inventory is empty or over limit");
    if (timeout_ms == 0 || timeout_ms > maximum_timeout_ms || timeout_ms > NumericLimits<u64>::max() - now_ms)
        return Error::from_string_literal("Storage write barrier timeout is invalid");

    StorageWriteBarrier barrier(operation_nonce, now_ms, now_ms + timeout_ms);
    barrier.m_expected_clients.ensure_capacity(expected_clients.size());
    for (auto client : expected_clients) {
        if (client == 0 || barrier.client_index(client).has_value())
            return Error::from_string_literal("Storage write barrier client inventory is invalid or duplicated");
        barrier.m_expected_clients.append({ .connection_incarnation = client });
    }
    return barrier;
}

Optional<size_t> StorageWriteBarrier::client_index(u64 incarnation) const
{
    for (size_t i = 0; i < m_expected_clients.size(); ++i) {
        if (m_expected_clients[i].connection_incarnation == incarnation)
            return i;
    }
    return {};
}

void StorageWriteBarrier::abort(Failure failure)
{
    if (m_state != State::Waiting)
        return;
    m_state = State::Aborted;
    m_failure = failure;
}

bool StorageWriteBarrier::observe_time(u64 now_ms)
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

ErrorOr<StorageWriteBarrier::Result> StorageWriteBarrier::acknowledge(u64 operation_nonce, u64 authenticated_connection_incarnation, u64 now_ms)
{
    if (m_state != State::Waiting)
        return Error::from_string_literal("Storage write barrier is already terminal");
    if (!observe_time(now_ms))
        return Error::from_string_literal("Storage write barrier timed out or observed a non-monotonic clock");
    if (operation_nonce != m_operation_nonce) {
        abort(Failure::StaleNonce);
        return Error::from_string_literal("Storage write barrier acknowledgement has stale nonce");
    }
    auto index = client_index(authenticated_connection_incarnation);
    if (!index.has_value()) {
        abort(Failure::UnexpectedClient);
        return Error::from_string_literal("Storage write barrier acknowledgement came from an unexpected connection");
    }
    auto& expected = m_expected_clients[*index];
    if (expected.acknowledged) {
        abort(Failure::DuplicateAcknowledgement);
        return Error::from_string_literal("Storage write barrier connection acknowledged more than once");
    }
    expected.acknowledged = true;
    bool all_acknowledged = true;
    for (auto const& client : m_expected_clients) {
        if (!client.acknowledged) {
            all_acknowledged = false;
            break;
        }
    }
    if (all_acknowledged)
        m_state = State::Complete;
    return result();
}

void StorageWriteBarrier::client_disconnected(u64 authenticated_connection_incarnation)
{
    if (m_state == State::Waiting && client_index(authenticated_connection_incarnation).has_value())
        abort(Failure::ClientDisconnected);
}

void StorageWriteBarrier::check_timeout(u64 now_ms)
{
    (void)observe_time(now_ms);
}

StorageWriteBarrier::Result StorageWriteBarrier::result() const
{
    size_t acknowledged = 0;
    for (auto const& client : m_expected_clients) {
        if (client.acknowledged)
            ++acknowledged;
    }
    return {
        .state = m_state,
        .failure = m_failure,
        .expected_client_count = m_expected_clients.size(),
        .acknowledged_client_count = acknowledged,
    };
}

}
