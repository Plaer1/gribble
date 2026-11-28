/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibTest/TestCase.h>
#include <LibWebView/TabCaptureReadiness.h>

using namespace WebView;

static TabCaptureReadiness::Participant participant(u64 page, u64 document)
{
    return {
        .page_id = Web::PageId { page },
        .document_id = { .namespace_id = 1, .local_id = document },
    };
}

static TabCaptureReadiness::ParticipantAcknowledgements fully_acknowledged()
{
    using Ack = TabCaptureReadiness::Acknowledgement;
    return {
        .history = Ack::Acknowledged,
        .form_state = Ack::Acknowledged,
        .scroll = Ack::Acknowledged,
        .session_storage = Ack::Acknowledged,
    };
}

TEST_CASE(missing_or_unknown_participant_acknowledgements_protect)
{
    Vector<TabCaptureReadiness::Participant> expected;
    expected.append(participant(1, 11));
    expected.append(participant(2, 22));
    auto readiness = MUST(TabCaptureReadiness::create(7, 3, 5, move(expected)));

    MUST(readiness.submit(3, 5, participant(1, 11), fully_acknowledged()));
    auto incomplete = readiness.result();
    EXPECT(!incomplete.complete);
    EXPECT(!incomplete.may_proceed());

    auto unknown = fully_acknowledged();
    unknown.form_state = TabCaptureReadiness::Acknowledgement::Unknown;
    MUST(readiness.submit(3, 5, participant(2, 22), unknown));
    EXPECT(!readiness.result().complete);
    EXPECT(!readiness.result().may_proceed());
}

TEST_CASE(unsupported_state_is_explicit_and_protects)
{
    Vector<TabCaptureReadiness::Participant> expected;
    expected.append(participant(10, 101));
    auto readiness = MUST(TabCaptureReadiness::create(8, 4, 6, move(expected)));
    auto acknowledgements = fully_acknowledged();
    acknowledgements.session_storage = TabCaptureReadiness::Acknowledgement::Unsupported;
    MUST(readiness.submit(4, 6, participant(10, 101), acknowledgements));

    auto result = readiness.result();
    EXPECT(!result.complete);
    EXPECT(result.contains_unsupported);
    EXPECT(!result.may_proceed());
}

TEST_CASE(stale_generation_epoch_and_duplicate_reply_protect)
{
    Vector<TabCaptureReadiness::Participant> stale_generation_expected;
    stale_generation_expected.append(participant(3, 33));
    auto stale_generation = MUST(TabCaptureReadiness::create(9, 5, 7, move(stale_generation_expected)));
    EXPECT(stale_generation.submit(4, 7, participant(3, 33), fully_acknowledged()).is_error());
    EXPECT_EQ(stale_generation.result().issue, TabCaptureReadiness::Issue::StaleGeneration);
    EXPECT(!stale_generation.result().may_proceed());

    Vector<TabCaptureReadiness::Participant> stale_epoch_expected;
    stale_epoch_expected.append(participant(3, 33));
    auto stale_epoch = MUST(TabCaptureReadiness::create(10, 5, 7, move(stale_epoch_expected)));
    EXPECT(stale_epoch.submit(5, 6, participant(3, 33), fully_acknowledged()).is_error());
    EXPECT_EQ(stale_epoch.result().issue, TabCaptureReadiness::Issue::StaleEpoch);

    Vector<TabCaptureReadiness::Participant> duplicate_expected;
    duplicate_expected.append(participant(3, 33));
    auto duplicate = MUST(TabCaptureReadiness::create(11, 5, 7, move(duplicate_expected)));
    MUST(duplicate.submit(5, 7, participant(3, 33), fully_acknowledged()));
    EXPECT(duplicate.submit(5, 7, participant(3, 33), fully_acknowledged()).is_error());
    EXPECT_EQ(duplicate.result().issue, TabCaptureReadiness::Issue::DuplicateReply);
    EXPECT(!duplicate.result().may_proceed());
}

TEST_CASE(unexpected_or_changed_document_identity_protects)
{
    Vector<TabCaptureReadiness::Participant> expected;
    expected.append(participant(12, 120));
    auto readiness = MUST(TabCaptureReadiness::create(12, 6, 8, move(expected)));
    EXPECT(readiness.submit(6, 8, participant(12, 121), fully_acknowledged()).is_error());
    EXPECT_EQ(readiness.result().issue, TabCaptureReadiness::Issue::UnexpectedParticipant);

    Vector<TabCaptureReadiness::Participant> original;
    original.append(participant(13, 130));
    auto changed = MUST(TabCaptureReadiness::create(13, 6, 8, move(original)));
    Vector<TabCaptureReadiness::Participant> current;
    current.append(participant(13, 131));
    EXPECT(changed.confirm_current_participants(6, 8, current).is_error());
    EXPECT_EQ(changed.result().issue, TabCaptureReadiness::Issue::ParticipantSetChanged);

    Vector<TabCaptureReadiness::Participant> two_expected;
    two_expected.append(participant(14, 140));
    two_expected.append(participant(15, 150));
    auto duplicate_current_readiness = MUST(TabCaptureReadiness::create(14, 6, 8, move(two_expected)));
    Vector<TabCaptureReadiness::Participant> repeated_current;
    repeated_current.append(participant(14, 140));
    repeated_current.append(participant(14, 140));
    EXPECT(duplicate_current_readiness.confirm_current_participants(6, 8, repeated_current).is_error());
    EXPECT_EQ(duplicate_current_readiness.result().issue, TabCaptureReadiness::Issue::ParticipantSetChanged);
}

TEST_CASE(current_participant_set_and_all_synthetic_acknowledgements_complete)
{
    Vector<TabCaptureReadiness::Participant> expected;
    expected.append(participant(20, 201));
    expected.append(participant(21, 211));
    Vector<TabCaptureReadiness::Participant> current;
    current.append(participant(20, 201));
    current.append(participant(21, 211));
    auto readiness = MUST(TabCaptureReadiness::create(14, 9, 2, move(expected)));

    MUST(readiness.submit(9, 2, participant(20, 201), fully_acknowledged()));
    MUST(readiness.submit(9, 2, participant(21, 211), fully_acknowledged()));
    EXPECT(!readiness.result().complete);
    MUST(readiness.confirm_current_participants(9, 2, current));
    auto result = readiness.result();
    EXPECT(result.complete);
    EXPECT(!result.contains_unsupported);
    EXPECT(result.may_proceed());
}

TEST_CASE(participant_confirmation_must_follow_latest_acknowledgement)
{
    Vector<TabCaptureReadiness::Participant> expected;
    expected.append(participant(40, 401));
    expected.append(participant(41, 411));
    Vector<TabCaptureReadiness::Participant> current;
    current.append(participant(40, 401));
    current.append(participant(41, 411));
    auto readiness = MUST(TabCaptureReadiness::create(16, 3, 7, move(expected)));

    // An early inventory check cannot serve as the final check after replies arrive.
    MUST(readiness.confirm_current_participants(3, 7, current));
    MUST(readiness.submit(3, 7, participant(40, 401), fully_acknowledged()));
    MUST(readiness.submit(3, 7, participant(41, 411), fully_acknowledged()));
    EXPECT(!readiness.result().complete);
    EXPECT(!readiness.result().may_proceed());

    MUST(readiness.confirm_current_participants(3, 7, current));
    EXPECT(readiness.result().may_proceed());
}

TEST_CASE(new_reply_after_inventory_confirmation_requires_reconfirmation)
{
    Vector<TabCaptureReadiness::Participant> expected;
    expected.append(participant(50, 501));
    expected.append(participant(51, 511));
    Vector<TabCaptureReadiness::Participant> current;
    current.append(participant(50, 501));
    current.append(participant(51, 511));
    auto readiness = MUST(TabCaptureReadiness::create(17, 4, 8, move(expected)));

    MUST(readiness.submit(4, 8, participant(50, 501), fully_acknowledged()));
    MUST(readiness.confirm_current_participants(4, 8, current));
    EXPECT(!readiness.result().complete);
    MUST(readiness.submit(4, 8, participant(51, 511), fully_acknowledged()));
    EXPECT(!readiness.result().complete);
    MUST(readiness.confirm_current_participants(4, 8, current));
    EXPECT(readiness.result().may_proceed());
}

TEST_CASE(changed_inventory_after_replies_invalidates_readiness)
{
    Vector<TabCaptureReadiness::Participant> expected;
    expected.append(participant(60, 601));
    auto readiness = MUST(TabCaptureReadiness::create(18, 5, 9, move(expected)));
    MUST(readiness.submit(5, 9, participant(60, 601), fully_acknowledged()));

    Vector<TabCaptureReadiness::Participant> changed;
    changed.append(participant(60, 602));
    EXPECT(readiness.confirm_current_participants(5, 9, changed).is_error());
    EXPECT_EQ(readiness.result().issue, TabCaptureReadiness::Issue::ParticipantSetChanged);
    EXPECT(!readiness.result().may_proceed());
}

TEST_CASE(invalid_or_empty_identity_sets_are_rejected)
{
    Vector<TabCaptureReadiness::Participant> empty;
    EXPECT(TabCaptureReadiness::create(15, 1, 1, move(empty)).is_error());

    Vector<TabCaptureReadiness::Participant> duplicate;
    duplicate.append(participant(30, 301));
    duplicate.append(participant(30, 301));
    EXPECT(TabCaptureReadiness::create(15, 1, 1, move(duplicate)).is_error());
}
