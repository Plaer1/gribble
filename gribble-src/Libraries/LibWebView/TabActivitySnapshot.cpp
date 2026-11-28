/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibWebView/TabActivitySnapshot.h>

namespace WebView {

static constexpr size_t maximum_participants = 4096;

static bool valid_signal_state(TabActivitySnapshot::SignalState state)
{
    switch (state) {
    case TabActivitySnapshot::SignalState::Unknown:
    case TabActivitySnapshot::SignalState::Inactive:
    case TabActivitySnapshot::SignalState::Active:
    case TabActivitySnapshot::SignalState::Unsupported:
        return true;
    }
    return false;
}

static bool every_signal_is_known(auto const& signals)
{
    for (auto state : signals) {
        if (state == TabActivitySnapshot::SignalState::Unknown)
            return false;
    }
    return true;
}

static bool every_signal_value_is_valid(auto const& signals)
{
    for (auto state : signals) {
        if (!valid_signal_state(state))
            return false;
    }
    return true;
}

static bool any_signal_is_active(auto const& signals)
{
    for (auto state : signals) {
        if (state == TabActivitySnapshot::SignalState::Active)
            return true;
    }
    return false;
}

static bool any_signal_is_unsupported(auto const& signals)
{
    for (auto state : signals) {
        if (state == TabActivitySnapshot::SignalState::Unsupported)
            return true;
    }
    return false;
}

static auto participant_signal_values(TabActivitySnapshot::ParticipantSignals const& signals)
{
    Vector<TabActivitySnapshot::SignalState> values;
    values.ensure_capacity(11);
    values.append(signals.audible);
    values.append(signals.capturing);
    values.append(signals.picture_in_picture);
    values.append(signals.downloads_or_uploads);
    values.append(signals.beforeunload_or_modal);
    values.append(signals.dirty_edits);
    values.append(signals.pending_transition);
    values.append(signals.keep_awake);
    values.append(signals.devtools);
    values.append(signals.device_or_lock_activity);
    values.append(signals.other_supported_capability);
    return values;
}

static auto browser_signal_values(TabActivitySnapshot::BrowserSignals const& signals)
{
    Vector<TabActivitySnapshot::SignalState> values;
    values.ensure_capacity(9);
    values.append(signals.foreground_in_any_window);
    values.append(signals.visible_split_view);
    values.append(signals.pinned_live_tab);
    values.append(signals.keep_awake_tab);
    values.append(signals.keep_awake_stack);
    values.append(signals.keep_awake_site);
    values.append(signals.transition_pending);
    values.append(signals.unsafe_navigation_or_history);
    values.append(signals.unresolved_ownership);
    return values;
}

ErrorOr<TabActivitySnapshot> TabActivitySnapshot::create(SessionTabId tab_id, u64 generation, Vector<Participant> expected_participants)
{
    if (tab_id <= 0 || generation == 0)
        return Error::from_string_literal("Tab activity snapshot requires a positive tab ID and generation");
    if (expected_participants.size() > maximum_participants)
        return Error::from_string_literal("Tab activity participant count exceeds the snapshot limit");

    TabActivitySnapshot snapshot(tab_id, generation);
    for (auto const& participant : expected_participants) {
        if (participant.page_id.value() == 0 || participant.document_id.namespace_id == 0 || participant.document_id.local_id == 0)
            return Error::from_string_literal("Tab activity participant identity must be positive");
        for (auto const& existing : snapshot.m_participants) {
            if (existing.participant == participant)
                return Error::from_string_literal("Tab activity participant list contains a duplicate identity");
        }
        snapshot.m_participants.append({ participant, {} });
    }
    return snapshot;
}

void TabActivitySnapshot::invalidate(Issue issue)
{
    if (m_issue == Issue::None)
        m_issue = issue;
}

ErrorOr<void> TabActivitySnapshot::submit(u64 generation, Participant const& participant, ParticipantSignals const& signals)
{
    if (generation != m_generation) {
        invalidate(Issue::StaleGeneration);
        return Error::from_string_literal("Stale tab activity generation");
    }

    auto it = m_participants.find_if([&](auto const& entry) { return entry.participant == participant; });
    if (it == m_participants.end()) {
        invalidate(Issue::UnexpectedParticipant);
        return Error::from_string_literal("Unexpected tab activity participant");
    }
    if (it->signals.has_value()) {
        invalidate(Issue::DuplicateReply);
        return Error::from_string_literal("Duplicate tab activity participant reply");
    }
    if (!every_signal_value_is_valid(participant_signal_values(signals))) {
        invalidate(Issue::InvalidSignalState);
        return Error::from_string_literal("Invalid tab activity signal state");
    }
    it->signals = signals;
    return {};
}

ErrorOr<void> TabActivitySnapshot::submit_browser_signals(u64 generation, BrowserSignals const& signals)
{
    if (generation != m_generation) {
        invalidate(Issue::StaleGeneration);
        return Error::from_string_literal("Stale browser activity generation");
    }
    if (m_browser_signals.has_value()) {
        invalidate(Issue::DuplicateBrowserReport);
        return Error::from_string_literal("Duplicate browser activity report");
    }
    if (!every_signal_value_is_valid(browser_signal_values(signals))) {
        invalidate(Issue::InvalidSignalState);
        return Error::from_string_literal("Invalid browser activity signal state");
    }
    m_browser_signals = signals;
    return {};
}

TabActivitySnapshot::Aggregate TabActivitySnapshot::aggregate() const
{
    Aggregate result {
        .issue = m_issue,
    };
    if (m_issue != Issue::None || m_participants.is_empty() || !m_browser_signals.has_value())
        return result;

    auto browser_values = browser_signal_values(m_browser_signals.value());
    if (!every_signal_is_known(browser_values))
        return result;
    bool hard_protection = false;
    result.has_active_signal |= any_signal_is_active(browser_values);
    result.has_unsupported_signal |= any_signal_is_unsupported(browser_values);
    // Pinning is a policy-only protection for automatic hibernation. The
    // aggregate intentionally leaves request-mode policy to its caller.
    result.automatic_only_protection = m_browser_signals->pinned_live_tab == SignalState::Active;
    for (size_t index = 0; index < browser_values.size(); ++index) {
        if (index == 2) // pinned_live_tab
            continue;
        if (browser_values[index] == SignalState::Active)
            hard_protection = true;
    }
    if (result.has_unsupported_signal)
        hard_protection = true;

    for (auto const& entry : m_participants) {
        if (!entry.signals.has_value())
            return result;
        auto values = participant_signal_values(entry.signals.value());
        if (!every_signal_is_known(values))
            return result;
        result.has_active_signal |= any_signal_is_active(values);
        result.has_unsupported_signal |= any_signal_is_unsupported(values);
        if (any_signal_is_active(values) || any_signal_is_unsupported(values))
            hard_protection = true;
    }

    result.complete = true;
    result.hard_protected_from_disposal = hard_protection;
    result.protected_from_disposal = result.hard_protected_from_disposal || result.automatic_only_protection;
    return result;
}

}
