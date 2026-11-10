/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Function.h>
#include <AK/Optional.h>
#include <AK/RefCounted.h>
#include <AK/RefPtr.h>
#include <AK/String.h>
#include <AK/Weakable.h>
#include <AK/Time.h>
#include <LibCore/Timer.h>
#include <LibWebCommon/HTML/CrossProcessId.h>
#include <LibWebCommon/HTML/SessionHistoryEntryIdentity.h>
#include <LibWebCommon/Page/PageId.h>
#include <LibWebView/ProcessManager.h>
#include <LibWebView/SessionHistory.h>
#include <LibWebView/SessionStore.h>
#include <LibWebView/StorageJar.h>
#include <LibWebView/TabHostRegistry.h>
#include <LibWebView/WebContentClient.h>
#include <LibWebView/WebContentPage.h>

namespace WebView {

class BrowsingSession;
class ViewImplementation;
class WebContentClient;
class TabHost;

// Coordinates only the source-side discard transaction. It is deliberately not a wake or startup-recovery API.
class WEBVIEW_API HibernationCoordinator final
    : public RefCounted<HibernationCoordinator>
    , public Weakable<HibernationCoordinator> {
public:
    enum class Outcome : u8 {
        Refused,
        Aborted,
        Hibernated,
        CommittedPendingRecovery,
        CommitOutcomeUncertain,
        RecoveryRequired,
    };

    struct Result {
        Outcome outcome { Outcome::Refused };
        String message;
    };

    struct PreparedWake {
        u64 operation_nonce { 0 };
        HibernationCandidateTicket candidate;
        HibernationWakeTicket wake_ticket;
        TabHostActivationTicket activation_ticket;
        NonnullRefPtr<WebContentPage> page;
        SessionHistorySnapshot history;
    };

    struct Request {
        WeakPtr<ViewImplementation> view;
        RefPtr<WebContentClient> client;
        SessionWindowId window_id { 0 };
        SessionTabId tab_id { 0 };
        u64 host_generation { 0 };
        Web::PageId page_id;
        Web::HTML::CrossProcessId traversable_id;
        Web::HTML::CrossProcessId document_id;
        Web::HTML::SessionHistoryEntryIdentity entry_identity;

        // These bounded UI hooks must use weak Qt lifetimes. The hard-protection hook also validates that the source
        // is still the exact browser-owned native GET admitted for this operation.
        Function<bool()> hard_protections_are_clear;
        Function<ErrorOr<void>()> fence_and_flush_live_window_topology;
        Function<void()> release_live_window_fence;
        Function<ErrorOr<void>(HibernationCandidateTicket const&)> mark_expected_source_death;
        Function<void(Result)> on_complete;
    };

    static NonnullRefPtr<HibernationCoordinator> create(BrowsingSession&);
    ~HibernationCoordinator();

    ErrorOr<u64> begin(Request);
    ErrorOr<PreparedWake> begin_wake(SessionWindowId, SessionTabId);
    ErrorOr<void> finalize_wake(PreparedWake const&, ViewImplementation const&, NonnullOwnPtr<TabHost>);
    ErrorOr<void> abort_wake(PreparedWake const&);
    ErrorOr<void> cancel(u64 operation_nonce);
    ErrorOr<void> retry_committed_release(u64 operation_nonce);
    void shutdown();
    bool source_is_supported_for_hibernation(ViewImplementation const&) const;
    bool matches_committed_source_ticket(HibernationCandidateTicket const&) const;

    // Application forwards these from its existing single ProcessManager observers. This class never replaces them.
    void process_state_observed(ProcessManager::ProcessStateObservation const&);
    void process_exited(ChildIdentity, Optional<int> exit_status);
    void process_observation_lost(ChildIdentity, int error_code);

    bool has_active_operation() const { return m_operation.has_value() || m_wake_operation.has_value(); }
    bool has_active_wake() const { return m_wake_operation.has_value(); }
    bool wake_recovery_required() const { return m_wake_recovery_required; }
    Optional<u64> active_operation_nonce() const;

private:
    explicit HibernationCoordinator(BrowsingSession&);

    struct Operation {
        enum class Phase : u8 {
            Preparing,
            Aborting,
            CommittedPendingRelease,
        };

        Request request;
        HibernationOperationTicket process_ticket;
        HibernationProcessHandle recovery_handle;
        TabModelSnapshot live_topology;
        Optional<SessionHistorySnapshot> candidate_history;
        Optional<SessionStorageSnapshot> candidate_storage;
        Optional<HibernationCandidateRecord> replacing_live_checkpoint_preimage;
        Optional<TabModelSnapshot> pending_topology;
        Optional<Web::HTML::SessionHistoryEntryPersistedState> prepared_viewport_state;
        URL::URL active_url;
        URL::Origin active_origin { URL::Origin::create_opaque() };
        u64 connection_incarnation { 0 };
        RefPtr<Core::Timer> timer;
        Phase phase { Phase::Preparing };
        bool prepared_reply_received { false };
        bool prepared_capture_succeeded { false };
        bool window_fenced { false };
        bool candidate_committed { false };
        bool candidate_commit_uncertain { false };
        bool registry_transition_started { false };
        bool expected_exit_marked { false };
        bool expected_exit_marking { false };
        bool terminal_observed { false };
        bool recovery_required { false };
        bool store_release_finalized { false };
        bool registry_release_committed { false };
        bool completion_sent { false };
    };

    struct WakeOperation {
        u64 operation_nonce { 0 };
        HibernationCandidateTicket candidate;
        HibernationStorageContentIdentity content_identity;
        TabModelSnapshot source_topology;
        Optional<TabModelSnapshot> pending_topology;
        TabHostActivationTicket activation_ticket;
        Optional<HibernationWakeTicket> wake_ticket;
        Optional<SessionHistorySnapshot> history;
        RefPtr<WebContentPage> page;
        Optional<ChildIdentity> child;
        Optional<HibernationProcessHandle> process_handle;
        bool process_bound { false };
        bool process_terminal { false };
        bool store_reset { false };
        bool store_finalized { false };
        bool registry_completed { false };
        bool cleanup_in_progress { false };
        bool recovery_required { false };
    };

    ErrorOr<void> validate_request(Request const&) const;
    bool operation_is_current(u64 operation_nonce) const;
    bool source_context_is_current(Operation const&) const;
    void did_receive_prepared(u64 operation_nonce, HibernationPrepareReply);
    void did_receive_resume_ack(u64 operation_nonce);
    void advance_if_stopped(u64 operation_nonce);
    void begin_abort(u64 operation_nonce, StringView reason);
    void begin_abort_cleanup_deadline(u64 operation_nonce);
    void force_cleanup_after_abort_deadline(u64 operation_nonce);
    void commit_candidate_and_release(u64 operation_nonce);
    ErrorOr<void> prove_candidate_outcome(Operation const&, bool& candidate_is_committed) const;
    ErrorOr<void> validate_live_checkpoint_preimage(Operation const&, HibernationCandidateLoad const&) const;
    ErrorOr<void> cleanup_uncommitted_wake_after_terminal(u64 operation_nonce);
    bool prepared_wake_matches(PreparedWake const&) const;
    ErrorOr<TabModelSnapshot> make_pending_topology(Operation const&);
    ErrorOr<TabModelSnapshot> make_final_topology(Operation const&) const;
    void continue_committed_release(u64 operation_nonce);
    void finalize_after_terminal(u64 operation_nonce);
    void settle_precommit_abort(u64 operation_nonce, Outcome, StringView message);
    void settle_committed_pending(u64 operation_nonce, StringView message);
    void settle_commit_outcome_uncertain(u64 operation_nonce, StringView message);
    void settle_recovery_required(u64 operation_nonce, StringView message);
    void finish_operation(u64 operation_nonce, Outcome, StringView message, bool release_fence);
    void arm_timer(u64 operation_nonce, AK::Duration, Function<void(HibernationCoordinator&, u64)> callback);
    static u64 allocate_operation_nonce();

    BrowsingSession& m_session;
    Optional<Operation> m_operation;
    Optional<WakeOperation> m_wake_operation;
    bool m_is_admitting { false };
    bool m_is_shutting_down { false };
    bool m_wake_recovery_required { false };
};

}
