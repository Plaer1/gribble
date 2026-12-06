/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/Vector.h>
#include <LibWebView/Export.h>

namespace WebView {

// A per-client same-connection ordering tracker only. It does not prove documents have stopped writing, authenticate
// IPC senders, close page admission, revoke storage IDs, or authorize hibernation/disposal.
class WEBVIEW_API StorageWriteBarrier {
public:
    static constexpr size_t maximum_clients = 4096;
    static constexpr u64 maximum_timeout_ms = 30'000;

    enum class State : u8 {
        Waiting,
        Complete,
        Aborted,
    };

    enum class Failure : u8 {
        None,
        InvalidOperation,
        InvalidClientSet,
        InvalidTimeout,
        Timeout,
        ClockMovedBackwards,
        StaleNonce,
        UnexpectedClient,
        DuplicateAcknowledgement,
        ClientDisconnected,
    };

    struct Result {
        State state { State::Waiting };
        Failure failure { Failure::None };
        size_t expected_client_count { 0 };
        size_t acknowledged_client_count { 0 };
    };

    struct ExpectedClient {
        u64 connection_incarnation { 0 };
        bool acknowledged { false };
    };

    static ErrorOr<StorageWriteBarrier> create(u64 operation_nonce, Vector<u64> expected_clients, u64 now_ms, u64 timeout_ms);

    ErrorOr<Result> acknowledge(u64 operation_nonce, u64 authenticated_connection_incarnation, u64 now_ms);
    void client_disconnected(u64 authenticated_connection_incarnation);
    void check_timeout(u64 now_ms);
    Result result() const;

    u64 operation_nonce() const { return m_operation_nonce; }
    Vector<ExpectedClient> const& expected_clients() const { return m_expected_clients; }

private:
    StorageWriteBarrier(u64 nonce, u64 last_observed_time, u64 deadline)
        : m_operation_nonce(nonce)
        , m_last_observed_time_ms(last_observed_time)
        , m_deadline_ms(deadline)
    {
    }

    void abort(Failure);
    bool observe_time(u64 now_ms);
    Optional<size_t> client_index(u64 incarnation) const;

    u64 m_operation_nonce { 0 };
    u64 m_last_observed_time_ms { 0 };
    u64 m_deadline_ms { 0 };
    Vector<ExpectedClient> m_expected_clients;
    State m_state { State::Waiting };
    Failure m_failure { Failure::None };
};

}
