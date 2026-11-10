/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/Optional.h>
#include <AK/Vector.h>
#include <LibWebCommon/HTML/CrossProcessId.h>
#include <LibWebCommon/Page/PageId.h>
#include <LibWebView/Export.h>
#include <LibWebView/SessionStore.h>

namespace WebView {

// A disconnected state-machine foundation for future traversable close coordination. It stores only the
// caller-supplied immutable inventory and acknowledgements; it does not freeze page admission, authenticate a client,
// close pages, drain IPC, revoke storage access, or authorize disposal.
class WEBVIEW_API TraversableCloseBarrier {
public:
    static constexpr size_t maximum_hosting_pages = 4096;
    static constexpr u64 maximum_timeout_ms = 30'000;

    struct OperationIdentity {
        // Browser-local session incarnation. This is not a pointer/address and is not sent over IPC as authority.
        u64 session_incarnation { 0 };
        SessionWindowId window_id { 0 };
        SessionTabId tab_id { 0 };
        Web::HTML::CrossProcessId traversable_id;
        u64 host_generation { 0 };
        u64 operation_nonce { 0 };

        bool operator==(OperationIdentity const&) const = default;
    };

    struct HostingPage {
        Web::PageId page_id;
        // Browser-owned, non-reused identity for one WebContentClient connection incarnation.
        u64 client_incarnation { 0 };

        bool operator==(HostingPage const&) const = default;
    };

    enum class State : u8 {
        Waiting,
        Complete,
        Aborted,
    };

    enum class Failure : u8 {
        None,
        InvalidIdentity,
        InvalidInventory,
        InvalidTimeout,
        Timeout,
        ClockMovedBackwards,
        StaleOperation,
        AdmissionChanged,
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

    static ErrorOr<TraversableCloseBarrier> create(OperationIdentity, u64 admission_revision, Vector<HostingPage>, u64 now_ms, u64 timeout_ms);

    ErrorOr<Result> acknowledge(OperationIdentity const&, u64 admission_revision, u64 client_incarnation, u64 now_ms);
    void observe_admission_revision(u64 current_revision);
    void client_disconnected(u64 client_incarnation);
    void check_timeout(u64 now_ms);

    OperationIdentity const& identity() const { return m_identity; }
    Vector<HostingPage> const& hosting_pages() const { return m_hosting_pages; }
    Result result() const;

private:
    struct ExpectedClient {
        u64 incarnation { 0 };
        bool acknowledged { false };
    };

    TraversableCloseBarrier(OperationIdentity identity, u64 admission_revision, u64 started_at_ms, u64 deadline_ms)
        : m_identity(identity)
        , m_admission_revision(admission_revision)
        , m_last_observed_time_ms(started_at_ms)
        , m_deadline_ms(deadline_ms)
    {
    }

    void abort(Failure);
    bool observe_time(u64 now_ms);
    Optional<size_t> client_index(u64 incarnation) const;

    OperationIdentity m_identity;
    u64 m_admission_revision { 0 };
    u64 m_last_observed_time_ms { 0 };
    u64 m_deadline_ms { 0 };
    Vector<HostingPage> m_hosting_pages;
    Vector<ExpectedClient> m_expected_clients;
    State m_state { State::Waiting };
    Failure m_failure { Failure::None };
};

}
