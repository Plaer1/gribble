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

// Tracks acknowledgement completeness only. Completion requires a current-participant
// confirmation after the latest accepted reply. This helper does not authenticate
// participants or ensure that the inventory remains stable after confirmation. It
// owns no captured state and cannot commit it, change a tab lifecycle, or dispose a host.
class WEBVIEW_API TabCaptureReadiness {
public:
    enum class Acknowledgement : u8 {
        Unknown,
        Acknowledged,
        Unsupported,
    };

    struct Participant {
        Web::PageId page_id;
        Web::HTML::CrossProcessId document_id;

        bool operator==(Participant const&) const = default;
    };

    struct ParticipantAcknowledgements {
        Acknowledgement history { Acknowledgement::Unknown };
        Acknowledgement form_state { Acknowledgement::Unknown };
        Acknowledgement scroll { Acknowledgement::Unknown };
        Acknowledgement session_storage { Acknowledgement::Unknown };
    };

    enum class Issue : u8 {
        None,
        InvalidIdentity,
        DuplicateExpectedParticipant,
        StaleGeneration,
        StaleEpoch,
        UnexpectedParticipant,
        DuplicateReply,
        ParticipantSetChanged,
        InvalidAcknowledgement,
    };

    struct Result {
        bool complete { false };
        bool contains_unsupported { false };
        Issue issue { Issue::None };

        bool may_proceed() const { return complete && issue == Issue::None && !contains_unsupported; }
    };

    static ErrorOr<TabCaptureReadiness> create(SessionTabId, u64 host_generation, u64 capture_epoch, Vector<Participant> expected_participants);

    ErrorOr<void> submit(u64 host_generation, u64 capture_epoch, Participant const&, ParticipantAcknowledgements const&);
    ErrorOr<void> confirm_current_participants(u64 host_generation, u64 capture_epoch, Vector<Participant> const&);

    SessionTabId tab_id() const { return m_tab_id; }
    u64 host_generation() const { return m_host_generation; }
    u64 capture_epoch() const { return m_capture_epoch; }
    size_t expected_participant_count() const { return m_participants.size(); }
    Result result() const;

private:
    struct ParticipantEntry {
        Participant participant;
        Optional<ParticipantAcknowledgements> acknowledgements;
    };

    TabCaptureReadiness(SessionTabId tab_id, u64 host_generation, u64 capture_epoch)
        : m_tab_id(tab_id)
        , m_host_generation(host_generation)
        , m_capture_epoch(capture_epoch)
    {
    }

    void invalidate(Issue);

    SessionTabId m_tab_id { 0 };
    u64 m_host_generation { 0 };
    u64 m_capture_epoch { 0 };
    Vector<ParticipantEntry> m_participants;
    Issue m_issue { Issue::None };
    bool m_participants_confirmed_after_latest_reply { false };
};

}
