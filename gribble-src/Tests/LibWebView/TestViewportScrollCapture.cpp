/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibTest/TestCase.h>
#include <LibWebView/ViewportScrollCapture.h>

using namespace WebView;

static ViewportScrollCaptureAccumulator::Participant participant(u64 local_id)
{
    auto id = Web::HTML::CrossProcessId { 7, local_id };
    return {
        .navigable_id = id,
        .document_id = { 8, local_id },
        .entry_identity = { .document_state_id = { 9, local_id }, .navigation_api_id = {} },
    };
}

static ViewportScrollCaptureAccumulator::Page page(u64 page_id, Vector<ViewportScrollCaptureAccumulator::Participant> participants)
{
    return { .page_id = Web::PageId { page_id }, .participants = move(participants) };
}

static Web::HTML::SessionHistoryEntryPersistedState persisted_state(ViewportScrollCaptureAccumulator::Participant const& expected)
{
    return {
        .entry_identity = expected.entry_identity,
        .scroll_position_data = { .viewport_scroll_position = Web::CSSPixelPoint { Web::CSSPixels { 13 }, Web::CSSPixels { 29 } } },
    };
}

static ErrorOr<ViewportScrollCaptureAccumulator::ReplyStatus> accept_page(ViewportScrollCaptureAccumulator& accumulator,
    SessionTabId tab_id, u64 host_generation, u64 caller_epoch, u64 operation_nonce,
    ViewportScrollCaptureAccumulator::Page const& page)
{
    Vector<Web::HTML::CrossProcessId> navigable_ids;
    Vector<Web::HTML::CrossProcessId> document_ids;
    Vector<Web::HTML::SessionHistoryEntryPersistedState> persisted_states;
    for (auto const& expected : page.participants) {
        navigable_ids.append(expected.navigable_id);
        document_ids.append(expected.document_id);
        persisted_states.append(persisted_state(expected));
    }
    return accumulator.accept_reply(tab_id, host_generation, caller_epoch, operation_nonce, page.page_id, true,
        move(navigable_ids), move(document_ids), move(persisted_states));
}

TEST_CASE(delayed_old_operation_reply_does_not_satisfy_reused_caller_epoch)
{
    constexpr SessionTabId tab_id = 17;
    constexpr u64 generation = 4;
    constexpr u64 epoch = 12;
    constexpr u64 old_nonce = 100;
    constexpr u64 current_nonce = 101;
    auto expected = page(3, { participant(1) });
    ViewportScrollCaptureAccumulator current { tab_id, generation, epoch, current_nonce, { expected } };

    auto old_reply = accept_page(current, tab_id, generation, epoch, old_nonce, expected);
    EXPECT(!old_reply.is_error());
    EXPECT_EQ(old_reply.value(), ViewportScrollCaptureAccumulator::ReplyStatus::IgnoredStale);
    EXPECT_EQ(current.replied_page_count(), 0u);
    EXPECT(!current.is_terminal());

    auto current_reply = accept_page(current, tab_id, generation, epoch, current_nonce, expected);
    EXPECT(!current_reply.is_error());
    EXPECT_EQ(current_reply.value(), ViewportScrollCaptureAccumulator::ReplyStatus::Complete);
    auto result = current.finish({ expected });
    EXPECT(!result.is_error());
    EXPECT_EQ(result.value().size(), 1u);
}

TEST_CASE(matching_operation_from_unexpected_page_is_rejected)
{
    auto expected = page(3, { participant(1) });
    ViewportScrollCaptureAccumulator accumulator { 17, 4, 12, 101, { expected } };
    auto unexpected = page(99, { participant(1) });

    auto result = accept_page(accumulator, 17, 4, 12, 101, unexpected);
    EXPECT(result.is_error());
    EXPECT(accumulator.is_terminal());
}

TEST_CASE(duplicate_page_reply_before_all_pages_complete_is_rejected)
{
    auto first = page(3, { participant(1) });
    auto second = page(4, { participant(2) });
    ViewportScrollCaptureAccumulator accumulator { 17, 4, 12, 101, { first, second } };

    auto first_result = accept_page(accumulator, 17, 4, 12, 101, first);
    EXPECT(!first_result.is_error());
    EXPECT_EQ(first_result.value(), ViewportScrollCaptureAccumulator::ReplyStatus::Pending);
    auto duplicate = accept_page(accumulator, 17, 4, 12, 101, first);
    EXPECT(duplicate.is_error());
    EXPECT(accumulator.is_terminal());
}

TEST_CASE(timeout_is_terminal_and_never_completes_capture)
{
    auto expected = page(3, { participant(1) });
    ViewportScrollCaptureAccumulator accumulator { 17, 4, 12, 101, { expected } };
    accumulator.fail_timeout();
    EXPECT(accumulator.is_terminal());
    EXPECT(accept_page(accumulator, 17, 4, 12, 101, expected).is_error());
}

TEST_CASE(two_page_participant_inventory_change_rejects_complete_replies)
{
    auto first = page(3, { participant(1) });
    auto second = page(4, { participant(2) });
    ViewportScrollCaptureAccumulator accumulator { 17, 4, 12, 101, { first, second } };

    auto first_result = accept_page(accumulator, 17, 4, 12, 101, first);
    auto second_result = accept_page(accumulator, 17, 4, 12, 101, second);
    EXPECT(!first_result.is_error());
    EXPECT_EQ(first_result.value(), ViewportScrollCaptureAccumulator::ReplyStatus::Pending);
    EXPECT(!second_result.is_error());
    EXPECT_EQ(second_result.value(), ViewportScrollCaptureAccumulator::ReplyStatus::Complete);

    auto changed_second = page(4, { participant(3) });
    auto result = accumulator.finish({ first, changed_second });
    EXPECT(result.is_error());
    EXPECT(accumulator.is_terminal());
}
