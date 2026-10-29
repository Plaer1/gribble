/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Vector.h>
#include <LibTest/TestCase.h>
#include <LibWebView/TabActivitySnapshot.h>

using namespace WebView;
using SignalState = TabActivitySnapshot::SignalState;

static TabActivitySnapshot::Participant participant(u64 page, u64 document)
{
    return {
        .page_id = Web::PageId { page },
        .document_id = { 10, document },
    };
}

static TabActivitySnapshot::ParticipantSignals inactive_participant_signals()
{
    return {
        .audible = SignalState::Inactive,
        .capturing = SignalState::Inactive,
        .picture_in_picture = SignalState::Inactive,
        .downloads_or_uploads = SignalState::Inactive,
        .beforeunload_or_modal = SignalState::Inactive,
        .dirty_edits = SignalState::Inactive,
        .pending_transition = SignalState::Inactive,
        .keep_awake = SignalState::Inactive,
        .devtools = SignalState::Inactive,
        .device_or_lock_activity = SignalState::Inactive,
        .other_supported_capability = SignalState::Inactive,
    };
}

static TabActivitySnapshot::BrowserSignals inactive_browser_signals()
{
    return {
        .foreground_in_any_window = SignalState::Inactive,
        .visible_split_view = SignalState::Inactive,
        .pinned_live_tab = SignalState::Inactive,
        .keep_awake_tab = SignalState::Inactive,
        .keep_awake_stack = SignalState::Inactive,
        .keep_awake_site = SignalState::Inactive,
        .transition_pending = SignalState::Inactive,
        .unsafe_navigation_or_history = SignalState::Inactive,
        .unresolved_ownership = SignalState::Inactive,
    };
}

TEST_CASE(all_expected_participants_must_report_before_aggregate_is_complete)
{
    Vector<TabActivitySnapshot::Participant> expected;
    expected.append(participant(1, 1));
    expected.append(participant(2, 2));
    auto snapshot = TabActivitySnapshot::create(44, 7, move(expected)).release_value();
    EXPECT(!snapshot.submit_browser_signals(7, inactive_browser_signals()).is_error());
    EXPECT(!snapshot.submit(7, participant(1, 1), inactive_participant_signals()).is_error());
    EXPECT(!snapshot.aggregate().complete);

    auto child_signals = inactive_participant_signals();
    child_signals.audible = SignalState::Active;
    EXPECT(!snapshot.submit(7, participant(2, 2), child_signals).is_error());
    auto aggregate = snapshot.aggregate();
    EXPECT(aggregate.complete);
    EXPECT(aggregate.has_active_signal);
    EXPECT(aggregate.protected_from_disposal);
}

TEST_CASE(unknown_and_unsupported_signals_conservatively_protect)
{
    Vector<TabActivitySnapshot::Participant> expected;
    expected.append(participant(3, 3));
    auto snapshot = TabActivitySnapshot::create(45, 8, move(expected)).release_value();
    EXPECT(!snapshot.submit_browser_signals(8, inactive_browser_signals()).is_error());
    auto signals = inactive_participant_signals();
    signals.device_or_lock_activity = SignalState::Unknown;
    EXPECT(!snapshot.submit(8, participant(3, 3), signals).is_error());
    EXPECT(!snapshot.aggregate().complete);
    EXPECT(snapshot.aggregate().protected_from_disposal);

    Vector<TabActivitySnapshot::Participant> another_expected;
    another_expected.append(participant(4, 4));
    auto unsupported = TabActivitySnapshot::create(46, 9, move(another_expected)).release_value();
    EXPECT(!unsupported.submit_browser_signals(9, inactive_browser_signals()).is_error());
    auto unsupported_signals = inactive_participant_signals();
    unsupported_signals.other_supported_capability = SignalState::Unsupported;
    EXPECT(!unsupported.submit(9, participant(4, 4), unsupported_signals).is_error());
    auto aggregate = unsupported.aggregate();
    EXPECT(aggregate.complete);
    EXPECT(aggregate.has_unsupported_signal);
    EXPECT(aggregate.protected_from_disposal);
    EXPECT(aggregate.is_protected_for(TabActivitySnapshot::RequestMode::Manual));
}

TEST_CASE(pinned_live_tab_is_automatic_only_protection)
{
    Vector<TabActivitySnapshot::Participant> expected;
    expected.append(participant(20, 20));
    auto snapshot = TabActivitySnapshot::create(60, 14, move(expected)).release_value();
    auto browser_signals = inactive_browser_signals();
    browser_signals.pinned_live_tab = SignalState::Active;
    EXPECT(!snapshot.submit_browser_signals(14, browser_signals).is_error());
    EXPECT(!snapshot.submit(14, participant(20, 20), inactive_participant_signals()).is_error());

    auto aggregate = snapshot.aggregate();
    EXPECT(aggregate.complete);
    EXPECT(aggregate.automatic_only_protection);
    EXPECT(!aggregate.hard_protected_from_disposal);
    EXPECT(aggregate.protected_from_disposal);
    EXPECT(!aggregate.is_protected_for(TabActivitySnapshot::RequestMode::Manual));
    EXPECT(aggregate.is_protected_for(TabActivitySnapshot::RequestMode::Automatic));
}

TEST_CASE(stale_unexpected_duplicate_and_duplicate_expected_participants_fail_closed)
{
    Vector<TabActivitySnapshot::Participant> expected;
    expected.append(participant(5, 5));
    auto snapshot = TabActivitySnapshot::create(47, 10, move(expected)).release_value();
    EXPECT(!snapshot.submit_browser_signals(10, inactive_browser_signals()).is_error());
    EXPECT(snapshot.submit(9, participant(5, 5), inactive_participant_signals()).is_error());
    EXPECT_EQ(snapshot.aggregate().issue, TabActivitySnapshot::Issue::StaleGeneration);
    EXPECT(!snapshot.aggregate().complete);

    Vector<TabActivitySnapshot::Participant> expected_again;
    expected_again.append(participant(6, 6));
    auto unexpected = TabActivitySnapshot::create(48, 11, move(expected_again)).release_value();
    EXPECT(!unexpected.submit_browser_signals(11, inactive_browser_signals()).is_error());
    EXPECT(unexpected.submit(11, participant(99, 99), inactive_participant_signals()).is_error());
    EXPECT_EQ(unexpected.aggregate().issue, TabActivitySnapshot::Issue::UnexpectedParticipant);

    Vector<TabActivitySnapshot::Participant> duplicate_expected;
    duplicate_expected.append(participant(7, 7));
    duplicate_expected.append(participant(7, 7));
    EXPECT(TabActivitySnapshot::create(49, 12, move(duplicate_expected)).is_error());

    Vector<TabActivitySnapshot::Participant> duplicate_reply_expected;
    duplicate_reply_expected.append(participant(8, 8));
    auto duplicate_reply = TabActivitySnapshot::create(50, 13, move(duplicate_reply_expected)).release_value();
    EXPECT(!duplicate_reply.submit_browser_signals(13, inactive_browser_signals()).is_error());
    EXPECT(!duplicate_reply.submit(13, participant(8, 8), inactive_participant_signals()).is_error());
    EXPECT(duplicate_reply.submit(13, participant(8, 8), inactive_participant_signals()).is_error());
    EXPECT_EQ(duplicate_reply.aggregate().issue, TabActivitySnapshot::Issue::DuplicateReply);
    EXPECT(!duplicate_reply.aggregate().complete);
}

TEST_CASE(dormant_metadata_only_scale_does_not_imply_participants_or_inactivity)
{
    for (SessionTabId tab_id = 1; tab_id <= 3000; ++tab_id) {
        auto metadata_only = TabActivitySnapshot::create(tab_id, 1, {}).release_value();
        EXPECT_EQ(metadata_only.expected_participant_count(), 0u);
        EXPECT(!metadata_only.aggregate().complete);
        EXPECT(metadata_only.aggregate().protected_from_disposal);
    }
}
