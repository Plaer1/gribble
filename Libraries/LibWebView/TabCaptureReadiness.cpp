/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibWebView/TabCaptureReadiness.h>

namespace WebView {

static constexpr size_t maximum_participants = 4096;

static bool valid_acknowledgement(TabCaptureReadiness::Acknowledgement acknowledgement)
{
    switch (acknowledgement) {
    case TabCaptureReadiness::Acknowledgement::Unknown:
    case TabCaptureReadiness::Acknowledgement::Acknowledged:
    case TabCaptureReadiness::Acknowledgement::Unsupported:
        return true;
    }
    return false;
}

static bool all_acknowledged(TabCaptureReadiness::ParticipantAcknowledgements const& acknowledgements)
{
    return acknowledgements.history == TabCaptureReadiness::Acknowledgement::Acknowledged
        && acknowledgements.form_state == TabCaptureReadiness::Acknowledgement::Acknowledged
        && acknowledgements.scroll == TabCaptureReadiness::Acknowledgement::Acknowledged
        && acknowledgements.session_storage == TabCaptureReadiness::Acknowledgement::Acknowledged;
}

static bool contains_unsupported(TabCaptureReadiness::ParticipantAcknowledgements const& acknowledgements)
{
    return acknowledgements.history == TabCaptureReadiness::Acknowledgement::Unsupported
        || acknowledgements.form_state == TabCaptureReadiness::Acknowledgement::Unsupported
        || acknowledgements.scroll == TabCaptureReadiness::Acknowledgement::Unsupported
        || acknowledgements.session_storage == TabCaptureReadiness::Acknowledgement::Unsupported;
}

static bool valid_acknowledgements(TabCaptureReadiness::ParticipantAcknowledgements const& acknowledgements)
{
    return valid_acknowledgement(acknowledgements.history)
        && valid_acknowledgement(acknowledgements.form_state)
        && valid_acknowledgement(acknowledgements.scroll)
        && valid_acknowledgement(acknowledgements.session_storage);
}

ErrorOr<TabCaptureReadiness> TabCaptureReadiness::create(SessionTabId tab_id, u64 host_generation, u64 capture_epoch, Vector<Participant> expected_participants)
{
    if (tab_id <= 0 || host_generation == 0 || capture_epoch == 0 || expected_participants.is_empty())
        return Error::from_string_literal("Tab capture readiness requires a tab, host generation, capture epoch, and participants");
    if (expected_participants.size() > maximum_participants)
        return Error::from_string_literal("Tab capture participant count exceeds the limit");

    TabCaptureReadiness readiness(tab_id, host_generation, capture_epoch);
    for (auto const& participant : expected_participants) {
        if (participant.page_id.value() == 0 || participant.document_id.namespace_id == 0 || participant.document_id.local_id == 0)
            return Error::from_string_literal("Tab capture participant identity must be positive");
        for (auto const& existing : readiness.m_participants) {
            if (existing.participant == participant)
                return Error::from_string_literal("Tab capture participant list contains a duplicate identity");
        }
        readiness.m_participants.append({ participant, {} });
    }
    return readiness;
}

void TabCaptureReadiness::invalidate(Issue issue)
{
    if (m_issue == Issue::None)
        m_issue = issue;
}

ErrorOr<void> TabCaptureReadiness::submit(u64 host_generation, u64 capture_epoch, Participant const& participant, ParticipantAcknowledgements const& acknowledgements)
{
    if (host_generation != m_host_generation) {
        invalidate(Issue::StaleGeneration);
        return Error::from_string_literal("Stale tab capture host generation");
    }
    if (capture_epoch != m_capture_epoch) {
        invalidate(Issue::StaleEpoch);
        return Error::from_string_literal("Stale tab capture epoch");
    }

    auto it = m_participants.find_if([&](auto const& entry) { return entry.participant == participant; });
    if (it == m_participants.end()) {
        invalidate(Issue::UnexpectedParticipant);
        return Error::from_string_literal("Unexpected tab capture participant or document identity");
    }
    if (it->acknowledgements.has_value()) {
        invalidate(Issue::DuplicateReply);
        return Error::from_string_literal("Duplicate tab capture participant acknowledgement");
    }
    if (!valid_acknowledgements(acknowledgements)) {
        invalidate(Issue::InvalidAcknowledgement);
        return Error::from_string_literal("Invalid tab capture acknowledgement state");
    }
    it->acknowledgements = acknowledgements;
    m_participants_confirmed_after_latest_reply = false;
    return {};
}

ErrorOr<void> TabCaptureReadiness::confirm_current_participants(u64 host_generation, u64 capture_epoch, Vector<Participant> const& current_participants)
{
    if (host_generation != m_host_generation) {
        invalidate(Issue::StaleGeneration);
        return Error::from_string_literal("Tab capture host generation changed");
    }
    if (capture_epoch != m_capture_epoch) {
        invalidate(Issue::StaleEpoch);
        return Error::from_string_literal("Tab capture epoch changed");
    }
    if (current_participants.size() != m_participants.size()) {
        invalidate(Issue::ParticipantSetChanged);
        return Error::from_string_literal("Tab capture participant set changed");
    }

    for (size_t index = 0; index < current_participants.size(); ++index) {
        auto const& participant = current_participants[index];
        for (size_t previous_index = 0; previous_index < index; ++previous_index) {
            if (current_participants[previous_index] == participant) {
                invalidate(Issue::ParticipantSetChanged);
                return Error::from_string_literal("Current tab capture participant list contains a duplicate identity");
            }
        }
        auto found = m_participants.find_if([&](auto const& entry) { return entry.participant == participant; });
        if (found == m_participants.end()) {
            invalidate(Issue::ParticipantSetChanged);
            return Error::from_string_literal("Tab capture document identity changed");
        }
    }
    m_participants_confirmed_after_latest_reply = true;
    return {};
}

TabCaptureReadiness::Result TabCaptureReadiness::result() const
{
    Result result {
        .issue = m_issue,
    };
    if (m_issue != Issue::None)
        return result;

    for (auto const& entry : m_participants) {
        if (!entry.acknowledgements.has_value())
            return result;
        auto const& acknowledgements = entry.acknowledgements.value();
        if (!valid_acknowledgements(acknowledgements))
            return { .issue = Issue::InvalidAcknowledgement };
        if (contains_unsupported(acknowledgements)) {
            result.contains_unsupported = true;
            return result;
        }
        if (!all_acknowledged(acknowledgements))
            return result;
    }

    if (!m_participants_confirmed_after_latest_reply)
        return result;

    result.complete = true;
    return result;
}

}
