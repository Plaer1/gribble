/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Function.h>
#include <AK/HashMap.h>
#include <AK/Optional.h>
#include <AK/RefCounted.h>
#include <AK/Weakable.h>
#include <AK/Time.h>
#include <LibCore/Timer.h>
#include <LibWebView/HibernationProcessHandle.h>
#include <LibWebView/ProcessManager.h>
#include <LibWebView/WebContentClient.h>
#include <Hub/HibernationJournal.h>

namespace Hub {

class Application;
class View;

class HibernationCoordinator final : public RefCounted<HibernationCoordinator>, public Weakable<HibernationCoordinator> {
public:
    enum class Outcome : u8 {
        Refused,
        Aborted,
        Hibernated,
        CommittedPendingRecovery,
        RecoveryRequired,
    };

    struct Result {
        u64 operation_nonce { 0 };
        Outcome outcome { Outcome::Refused };
        String message;
    };

    struct WakePreparation {
        u64 operation_nonce { 0 };
        NonnullOwnPtr<WebView::StorageJar> session_storage;
    };

    static NonnullRefPtr<HibernationCoordinator> create(Application&);
    ~HibernationCoordinator();

    ErrorOr<u64> begin(u64 view_id, Function<void(Result)> on_complete);
    ErrorOr<void> cancel(u64 view_id, u64 operation_nonce);
    ErrorOr<Optional<WakePreparation>> prepare_wake(WebView::BrowsingSession&, WebView::LogicalTabIdentity const&, WebView::SessionWindowId, u64 view_id);
    ErrorOr<void> finish_wake_bootstrap(u64 view_id, u64 operation_nonce);
    ErrorOr<void> abort_wake_bootstrap(u64 view_id, u64 operation_nonce);
    void view_will_be_destroyed(u64 view_id);
    bool source_is_supported_for_hibernation(View const&) const;
    bool has_active_operation_for_view(u64 view_id) const;
    bool matches_expected_source_exit(WebView::ChildIdentity) const;

    void process_state_observed(WebView::ProcessManager::ProcessStateObservation const&);
    void process_exited(WebView::ChildIdentity, Optional<int> exit_status);
    void process_observation_lost(WebView::ChildIdentity, int error_code);
    void shutdown();

    bool has_active_operation() const { return m_operation.has_value() || !m_wake_operations.is_empty(); }
    bool has_active_wake() const { return !m_wake_operations.is_empty(); }

private:
    explicit HibernationCoordinator(Application&);

    struct Operation {
        enum class Phase : u8 {
            Preparing,
            Aborting,
            CommittedPendingTerminal,
        };

        u64 nonce { 0 };
        u64 view_id { 0 };
        WebView::LogicalTabIdentity identity;
        WebView::SessionWindowId window_id { 0 };
        u64 source_generation { 0 };
        WebView::HibernationOperationTicket process_ticket;
        WebView::HibernationProcessHandle process_handle;
        RefPtr<WebView::WebContentClient> client;
        NonnullRefPtr<HibernationJournal> journal;
        Web::PageId page_id;
        Web::HTML::CrossProcessId traversable_id;
        Web::HTML::CrossProcessId document_id;
        Web::HTML::SessionHistoryEntryIdentity entry_identity;
        URL::URL active_url;
        URL::Origin active_origin { URL::Origin::create_opaque() };
        RefPtr<Core::Timer> timer;
        Function<void(Result)> on_complete;
        String abort_message;
        Optional<WebView::HibernationPrepareReply> prepare_reply;
        Optional<WebView::SessionStorageSnapshot> storage_snapshot;
        Optional<WebView::SessionHistorySnapshot> history_snapshot;
        Optional<HibernationCandidateTicket> committed_ticket;
        Phase phase { Phase::Preparing };
        bool observed_stopped { false };
        bool resume_acknowledged { false };
        bool candidate_committed { false };
        bool expected_exit_registered { false };
        bool terminal_observed { false };
        bool shutting_down { false };
    };

    struct WakeOperation {
        u64 nonce { 0 };
        u64 view_id { 0 };
        WebView::LogicalTabIdentity identity;
        WebView::SessionWindowId window_id { 0 };
        HibernationCandidateTicket candidate;
        HibernationWakeTicket wake_ticket;
        NonnullRefPtr<HibernationJournal> journal;
        WebView::SessionStorageSnapshot storage_snapshot;
        WebView::SessionHistorySnapshot history;
        Optional<WebView::HibernationProcessHandle> process_handle;
        Optional<WebView::ChildIdentity> child;
        Optional<Web::PageId> page_id;
        bool process_bound { false };
        bool abort_requested { false };
    };

    bool operation_is_current(u64) const;
    bool source_context_is_current(Operation const&) const;
    void did_receive_prepared(u64, WebView::HibernationPrepareReply);
    void did_receive_resume_ack(u64);
    void advance_if_stopped(u64);
    void begin_abort(u64, StringView);
    void commit_and_release(u64);
    void finish_after_terminal(u64);
    void settle(u64, Outcome, StringView);
    void arm_timer(u64, AK::Duration, Function<void(HibernationCoordinator&, u64)>);

    Application& m_application;
    Optional<Operation> m_operation;
    HashMap<u64, WakeOperation> m_wake_operations;
    bool m_is_admitting { false };
    bool m_is_shutting_down { false };
    u64 m_last_nonce { 0 };
};

}
