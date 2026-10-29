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

// This is an aggregation DTO only. It neither polls nor creates pages, and it
// deliberately has no direct conversion to TabHibernationPolicy::Input.
class WEBVIEW_API TabActivitySnapshot {
public:
    enum class SignalState : u8 {
        Unknown,
        Inactive,
        Active,
        Unsupported,
    };

    struct Participant {
        Web::PageId page_id;
        Web::HTML::CrossProcessId document_id;

        bool operator==(Participant const&) const = default;
    };

    // Each expected document reports every field. Unsupported means the
    // capability exists but this build cannot prove it inactive; it protects.
    struct ParticipantSignals {
        SignalState audible { SignalState::Unknown };
        SignalState capturing { SignalState::Unknown };
        SignalState picture_in_picture { SignalState::Unknown };
        SignalState downloads_or_uploads { SignalState::Unknown };
        SignalState beforeunload_or_modal { SignalState::Unknown };
        SignalState dirty_edits { SignalState::Unknown };
        SignalState pending_transition { SignalState::Unknown };
        SignalState keep_awake { SignalState::Unknown };
        SignalState devtools { SignalState::Unknown };
        SignalState device_or_lock_activity { SignalState::Unknown };
        SignalState other_supported_capability { SignalState::Unknown };
    };

    // These facts are owned by the browser, not inferred from renderer
    // responses. They are still unknown until the browser supplies a report.
    struct BrowserSignals {
        SignalState foreground_in_any_window { SignalState::Unknown };
        SignalState visible_split_view { SignalState::Unknown };
        SignalState pinned_live_tab { SignalState::Unknown };
        SignalState keep_awake_tab { SignalState::Unknown };
        SignalState keep_awake_stack { SignalState::Unknown };
        SignalState keep_awake_site { SignalState::Unknown };
        SignalState transition_pending { SignalState::Unknown };
        SignalState unsafe_navigation_or_history { SignalState::Unknown };
        SignalState unresolved_ownership { SignalState::Unknown };
    };

    enum class Issue : u8 {
        None,
        InvalidIdentity,
        DuplicateExpectedParticipant,
        StaleGeneration,
        UnexpectedParticipant,
        DuplicateReply,
        DuplicateBrowserReport,
        InvalidSignalState,
    };

    enum class RequestMode : u8 {
        Manual,
        Automatic,
    };

    struct Aggregate {
        bool complete { false };
        bool protected_from_disposal { true };
        bool hard_protected_from_disposal { true };
        bool automatic_only_protection { false };
        bool has_active_signal { false };
        bool has_unsupported_signal { false };
        Issue issue { Issue::None };

        bool is_protected_for(RequestMode mode) const
        {
            return !complete || hard_protected_from_disposal || (mode == RequestMode::Automatic && automatic_only_protection);
        }
    };

    static ErrorOr<TabActivitySnapshot> create(SessionTabId, u64 generation, Vector<Participant> expected_participants);

    ErrorOr<void> submit(u64 generation, Participant const&, ParticipantSignals const&);
    ErrorOr<void> submit_browser_signals(u64 generation, BrowserSignals const&);

    SessionTabId tab_id() const { return m_tab_id; }
    u64 generation() const { return m_generation; }
    size_t expected_participant_count() const { return m_participants.size(); }
    Aggregate aggregate() const;

private:
    struct ParticipantEntry {
        Participant participant;
        Optional<ParticipantSignals> signals;
    };

    TabActivitySnapshot(SessionTabId tab_id, u64 generation)
        : m_tab_id(tab_id)
        , m_generation(generation)
    {
    }

    void invalidate(Issue);

    SessionTabId m_tab_id { 0 };
    u64 m_generation { 0 };
    Vector<ParticipantEntry> m_participants;
    Optional<BrowserSignals> m_browser_signals;
    Issue m_issue { Issue::None };
};

}
