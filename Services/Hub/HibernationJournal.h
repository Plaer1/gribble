/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/Badge.h>
#include <AK/NonnullRefPtr.h>
#include <AK/Optional.h>
#include <AK/RefCounted.h>
#include <AK/String.h>
#include <LibDatabase/Database.h>
#include <LibHTTP/Cookie/Cookie.h>
#include <LibWebView/HibernationProcessIdentity.h>
#include <LibWebView/SessionHistory.h>
#include <LibWebView/SessionIds.h>
#include <LibWebView/StorageJar.h>
#include <UI/Qt/SessionHistorySnapshotStorage.h>

namespace Hub {

class HibernationCoordinator;
class Application;

enum class HibernationCandidatePhase : u8 {
    AwaitingRelease,
    Hibernated,
    PendingWake,
};

struct HibernationCandidateTicket {
    WebView::LogicalTabIdentity logical_tab;
    u64 source_generation { 0 };
    u64 target_generation { 0 };
    u64 operation_nonce { 0 };
    WebView::HibernationVerifiedProcessIdentity source_process;
    i64 source_page_id { 0 };

    bool operator==(HibernationCandidateTicket const&) const = default;
};

struct HibernationWakeTicket {
    HibernationCandidateTicket candidate;
    u64 wake_nonce { 0 };
    u64 target_generation { 0 };
    u64 storage_revision { 0 };
    String storage_digest;

    bool operator==(HibernationWakeTicket const&) const = default;
};

struct HibernationCandidate {
    HibernationCandidateTicket ticket;
    HibernationCandidatePhase phase { HibernationCandidatePhase::AwaitingRelease };
    WebView::SessionStorageSnapshot session_storage;
    u64 storage_revision { 0 };
    WebView::SessionHistorySnapshot history;
    HTTP::Cookie::SameSiteStatus current_navigation_same_site_status { HTTP::Cookie::SameSiteStatus::CrossSite };
    Optional<u64> wake_nonce;
    Optional<u64> wake_target_generation;
    Optional<WebView::HibernationVerifiedProcessIdentity> wake_process;
    Optional<i64> wake_page_id;
};

// Hub-owned candidate journal. It records only recoverable hibernation state; ordinary tabs/windows/history remain
// owned by the native UI SessionStore. The private instance uses SQLite memory storage and never writes a profile DB.
class HibernationJournal final : public RefCounted<HibernationJournal> {
public:
    static ErrorOr<NonnullRefPtr<HibernationJournal>> create(ByteString const& profile_data_directory, bool is_private);

    ErrorOr<void> begin_release(Badge<HibernationCoordinator>, HibernationCandidateTicket const&, WebView::SessionStorageSnapshot const&, WebView::SessionHistorySnapshot const&, HTTP::Cookie::SameSiteStatus);
    ErrorOr<void> finish_release(Badge<HibernationCoordinator>, HibernationCandidateTicket const&);
    ErrorOr<Optional<HibernationCandidate>> load(WebView::LogicalTabIdentity const&) const;
    ErrorOr<HibernationWakeTicket> begin_wake(Badge<HibernationCoordinator>, WebView::LogicalTabIdentity const&, u64 wake_nonce);
    ErrorOr<void> bind_wake_process(Badge<HibernationCoordinator>, HibernationWakeTicket const&, WebView::HibernationVerifiedProcessIdentity const&, i64 page_id);
    ErrorOr<void> abort_wake(Badge<HibernationCoordinator>, HibernationWakeTicket const&);
    ErrorOr<void> recover_bound_wake_after_terminal(Badge<HibernationCoordinator>, HibernationCandidate const&);
    ErrorOr<void> complete_wake(Badge<HibernationCoordinator>, HibernationWakeTicket const&, WebView::HibernationVerifiedProcessIdentity const&, i64 page_id);
    ErrorOr<void> forget(Badge<HibernationCoordinator>, WebView::LogicalTabIdentity const&);
    ErrorOr<void> forget(Badge<Application>, WebView::LogicalTabIdentity const&);
    ErrorOr<void> clear_session_storage_accessed_since(Badge<Application>, UnixDateTime);
    ErrorOr<bool> has_candidates() const;

private:
    struct Statements {
        Database::StatementID insert_anchor;
        Database::StatementID insert_candidate;
        Database::StatementID delete_history;
        Database::StatementID select_candidate;
        Database::StatementID update_phase;
        Database::StatementID begin_wake;
        Database::StatementID bind_wake_process;
        Database::StatementID clear_wake;
        Database::StatementID recover_bound_wake;
        Database::StatementID complete_wake;
        Database::StatementID delete_candidate;
        Database::StatementID select_any;
        Database::StatementID select_candidate_page;
        Database::StatementID update_candidate_storage;
    };

    HibernationJournal(NonnullRefPtr<Database::Database>, Ladybird::SessionHistorySnapshotStatements, Statements);
    static ErrorOr<void> migrate_schema(Database::Database&);
    ErrorOr<void> validate_ticket(HibernationCandidateTicket const&) const;
    ErrorOr<void> forget_impl(WebView::LogicalTabIdentity const&);

    NonnullRefPtr<Database::Database> m_database;
    Ladybird::SessionHistorySnapshotStatements m_snapshot_statements;
    Statements m_statements;
};

}
