/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/NumericLimits.h>
#include <LibTest/TestCase.h>
#include <LibWebView/TraversableCloseBarrier.h>

using namespace WebView;

static TraversableCloseBarrier::OperationIdentity operation_identity()
{
    return {
        .session_incarnation = 7,
        .window_id = 3,
        .tab_id = 11,
        .traversable_id = { .namespace_id = 2, .local_id = 9 },
        .host_generation = 4,
        .operation_nonce = 5,
    };
}

static Vector<TraversableCloseBarrier::HostingPage> hosting_pages()
{
    // Two pages can belong to one renderer connection, so the required acknowledgement set is by client incarnation,
    // not page count.
    return {
        { .page_id = Web::PageId { 21 }, .client_incarnation = 100 },
        { .page_id = Web::PageId { 22 }, .client_incarnation = 100 },
        { .page_id = Web::PageId { 31 }, .client_incarnation = 200 },
    };
}

TEST_CASE(wait_for_each_expected_client_before_complete)
{
    auto barrier = MUST(TraversableCloseBarrier::create(operation_identity(), 8, hosting_pages(), 100, 500));
    EXPECT_EQ(barrier.result().expected_client_count, 2u);
    EXPECT_EQ(barrier.acknowledge(operation_identity(), 8, 100, 101).value().state, TraversableCloseBarrier::State::Waiting);
    EXPECT_EQ(barrier.result().acknowledged_client_count, 1u);
    EXPECT_EQ(barrier.acknowledge(operation_identity(), 8, 200, 102).value().state, TraversableCloseBarrier::State::Complete);
    EXPECT_EQ(barrier.result().failure, TraversableCloseBarrier::Failure::None);
}

TEST_CASE(stale_identity_admission_change_and_duplicate_abort)
{
    auto stale = MUST(TraversableCloseBarrier::create(operation_identity(), 8, hosting_pages(), 100, 500));
    auto changed_identity = operation_identity();
    ++changed_identity.host_generation;
    EXPECT(stale.acknowledge(changed_identity, 8, 100, 101).is_error());
    EXPECT_EQ(stale.result().failure, TraversableCloseBarrier::Failure::StaleOperation);

    auto admission = MUST(TraversableCloseBarrier::create(operation_identity(), 8, hosting_pages(), 100, 500));
    admission.observe_admission_revision(9);
    EXPECT_EQ(admission.result().failure, TraversableCloseBarrier::Failure::AdmissionChanged);
    EXPECT(admission.acknowledge(operation_identity(), 8, 100, 101).is_error());

    auto duplicate = MUST(TraversableCloseBarrier::create(operation_identity(), 8, hosting_pages(), 100, 500));
    MUST(duplicate.acknowledge(operation_identity(), 8, 100, 101));
    EXPECT(duplicate.acknowledge(operation_identity(), 8, 100, 102).is_error());
    EXPECT_EQ(duplicate.result().failure, TraversableCloseBarrier::Failure::DuplicateAcknowledgement);
}

TEST_CASE(unexpected_client_timeout_clock_regression_and_disconnect_abort)
{
    auto unexpected = MUST(TraversableCloseBarrier::create(operation_identity(), 8, hosting_pages(), 100, 500));
    EXPECT(unexpected.acknowledge(operation_identity(), 8, 300, 101).is_error());
    EXPECT_EQ(unexpected.result().failure, TraversableCloseBarrier::Failure::UnexpectedClient);

    auto timeout = MUST(TraversableCloseBarrier::create(operation_identity(), 8, hosting_pages(), 100, 50));
    timeout.check_timeout(150);
    EXPECT_EQ(timeout.result().failure, TraversableCloseBarrier::Failure::Timeout);

    auto backwards = MUST(TraversableCloseBarrier::create(operation_identity(), 8, hosting_pages(), 100, 500));
    EXPECT(backwards.acknowledge(operation_identity(), 8, 100, 99).is_error());
    EXPECT_EQ(backwards.result().failure, TraversableCloseBarrier::Failure::ClockMovedBackwards);

    auto disconnected = MUST(TraversableCloseBarrier::create(operation_identity(), 8, hosting_pages(), 100, 500));
    disconnected.client_disconnected(200);
    EXPECT_EQ(disconnected.result().failure, TraversableCloseBarrier::Failure::ClientDisconnected);
}

TEST_CASE(reject_invalid_or_duplicate_source_inventory)
{
    EXPECT(TraversableCloseBarrier::create(operation_identity(), 8, {}, 100, 500).is_error());

    auto duplicate = hosting_pages();
    duplicate.append(duplicate[0]);
    EXPECT(TraversableCloseBarrier::create(operation_identity(), 8, move(duplicate), 100, 500).is_error());

    auto duplicate_page_across_clients = hosting_pages();
    duplicate_page_across_clients[1].page_id = duplicate_page_across_clients[0].page_id;
    duplicate_page_across_clients[1].client_incarnation = 300;
    EXPECT(TraversableCloseBarrier::create(operation_identity(), 8, move(duplicate_page_across_clients), 100, 500).is_error());

    auto invalid = hosting_pages();
    invalid[0].client_incarnation = 0;
    EXPECT(TraversableCloseBarrier::create(operation_identity(), 8, move(invalid), 100, 500).is_error());
}

TEST_CASE(timeout_boundaries_and_deadline_overflow)
{
    EXPECT(TraversableCloseBarrier::create(operation_identity(), 8, hosting_pages(), 100, 0).is_error());
    EXPECT(TraversableCloseBarrier::create(operation_identity(), 8, hosting_pages(), 100, TraversableCloseBarrier::maximum_timeout_ms + 1).is_error());

    auto maximum_timeout = MUST(TraversableCloseBarrier::create(operation_identity(), 8, hosting_pages(), 100, TraversableCloseBarrier::maximum_timeout_ms));
    EXPECT_EQ(maximum_timeout.result().state, TraversableCloseBarrier::State::Waiting);
    maximum_timeout.check_timeout(100 + TraversableCloseBarrier::maximum_timeout_ms - 1);
    EXPECT_EQ(maximum_timeout.result().state, TraversableCloseBarrier::State::Waiting);
    maximum_timeout.check_timeout(100 + TraversableCloseBarrier::maximum_timeout_ms);
    EXPECT_EQ(maximum_timeout.result().failure, TraversableCloseBarrier::Failure::Timeout);

    EXPECT(TraversableCloseBarrier::create(operation_identity(), 8, hosting_pages(), NumericLimits<u64>::max() - 5, 10).is_error());
}
