/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/NumericLimits.h>
#include <LibTest/TestCase.h>
#include <LibWebView/StorageWriteBarrier.h>

using namespace WebView;

TEST_CASE(wait_for_every_connection_incarnation)
{
    auto barrier = MUST(StorageWriteBarrier::create(91, { 100, 200 }, 10, 100));
    auto first = MUST(barrier.acknowledge(91, 100, 11));
    EXPECT_EQ(first.state, StorageWriteBarrier::State::Waiting);
    EXPECT_EQ(first.acknowledged_client_count, 1u);
    auto second = MUST(barrier.acknowledge(91, 200, 12));
    EXPECT_EQ(second.state, StorageWriteBarrier::State::Complete);
    EXPECT_EQ(second.failure, StorageWriteBarrier::Failure::None);
}

TEST_CASE(reject_stale_nonce_unexpected_and_duplicate_acknowledgements)
{
    auto stale = MUST(StorageWriteBarrier::create(91, { 100, 200 }, 10, 100));
    EXPECT(stale.acknowledge(90, 100, 11).is_error());
    EXPECT_EQ(stale.result().failure, StorageWriteBarrier::Failure::StaleNonce);

    auto unexpected = MUST(StorageWriteBarrier::create(91, { 100, 200 }, 10, 100));
    EXPECT(unexpected.acknowledge(91, 300, 11).is_error());
    EXPECT_EQ(unexpected.result().failure, StorageWriteBarrier::Failure::UnexpectedClient);

    auto duplicate = MUST(StorageWriteBarrier::create(91, { 100, 200 }, 10, 100));
    MUST(duplicate.acknowledge(91, 100, 11));
    EXPECT(duplicate.acknowledge(91, 100, 12).is_error());
    EXPECT_EQ(duplicate.result().failure, StorageWriteBarrier::Failure::DuplicateAcknowledgement);
}

TEST_CASE(timeout_disconnect_and_non_monotonic_time_abort)
{
    auto timeout = MUST(StorageWriteBarrier::create(91, { 100, 200 }, 10, 20));
    timeout.check_timeout(30);
    EXPECT_EQ(timeout.result().failure, StorageWriteBarrier::Failure::Timeout);

    auto disconnected = MUST(StorageWriteBarrier::create(91, { 100, 200 }, 10, 20));
    disconnected.client_disconnected(200);
    EXPECT_EQ(disconnected.result().failure, StorageWriteBarrier::Failure::ClientDisconnected);

    auto backwards = MUST(StorageWriteBarrier::create(91, { 100, 200 }, 10, 20));
    EXPECT(backwards.acknowledge(91, 100, 9).is_error());
    EXPECT_EQ(backwards.result().failure, StorageWriteBarrier::Failure::ClockMovedBackwards);
}

TEST_CASE(reject_invalid_inventory_nonce_and_timeout)
{
    EXPECT(StorageWriteBarrier::create(0, { 100 }, 10, 20).is_error());
    EXPECT(StorageWriteBarrier::create(91, {}, 10, 20).is_error());
    EXPECT(StorageWriteBarrier::create(91, { 0 }, 10, 20).is_error());
    EXPECT(StorageWriteBarrier::create(91, { 100, 100 }, 10, 20).is_error());
    EXPECT(StorageWriteBarrier::create(91, { 100 }, 10, 0).is_error());
    EXPECT(StorageWriteBarrier::create(91, { 100 }, 10, StorageWriteBarrier::maximum_timeout_ms + 1).is_error());
    EXPECT(StorageWriteBarrier::create(91, { 100 }, NumericLimits<u64>::max() - 5, 10).is_error());

    Vector<u64> too_many;
    too_many.ensure_capacity(StorageWriteBarrier::maximum_clients + 1);
    for (size_t i = 1; i <= StorageWriteBarrier::maximum_clients + 1; ++i)
        too_many.append(i);
    EXPECT(StorageWriteBarrier::create(91, move(too_many), 10, 20).is_error());
}
