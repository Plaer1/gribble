/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Vector.h>
#include <LibRequests/ResponseBodyFilterBuffer.h>
#include <LibTest/TestCase.h>

static ReadonlyBytes bytes(StringView value)
{
    return { reinterpret_cast<u8 const*>(value.characters_without_null_termination()), value.bytes().size() };
}

static void expect_bytes(ReadonlyBytes actual, StringView expected)
{
    EXPECT_EQ(actual.size(), expected.bytes().size());
    if (actual.size() != expected.bytes().size())
        return;
    EXPECT(__builtin_memcmp(actual.data(), expected.characters_without_null_termination(), actual.size()) == 0);
}

TEST_CASE(empty_and_exact_limit_bodies_complete_once)
{
    Requests::ResponseBodyFilterBuffer empty(4);
    auto empty_body = empty.finish();
    EXPECT(empty_body.has_value());
    if (empty_body.has_value())
        EXPECT(empty_body->is_empty());
    EXPECT_EQ(empty.state(), Requests::ResponseBodyFilterBuffer::State::Completed);
    EXPECT(!empty.finish().has_value());
    EXPECT(!empty.cancel());

    Requests::ResponseBodyFilterBuffer exact(4);
    EXPECT_EQ(exact.append(bytes("ab"sv)), Requests::ResponseBodyFilterBuffer::AppendResult::Buffered);
    EXPECT_EQ(exact.append(bytes("cd"sv)), Requests::ResponseBodyFilterBuffer::AppendResult::Buffered);
    EXPECT_EQ(exact.retained_size(), 4u);
    auto body = exact.finish();
    EXPECT(body.has_value());
    if (body.has_value())
        expect_bytes({ body->data(), body->size() }, "abcd"sv);
}

TEST_CASE(crossing_chunk_is_not_retained_and_prefix_is_transferred_once)
{
    Requests::ResponseBodyFilterBuffer buffer(3);
    EXPECT_EQ(buffer.append(bytes("ab"sv)), Requests::ResponseBodyFilterBuffer::AppendResult::Buffered);
    EXPECT_EQ(buffer.append(bytes("cd"sv)), Requests::ResponseBodyFilterBuffer::AppendResult::SwitchedToPassThrough);
    EXPECT_EQ(buffer.state(), Requests::ResponseBodyFilterBuffer::State::PassThrough);
    EXPECT_EQ(buffer.retained_size(), 2u);

    auto prefix = buffer.take_passthrough_prefix();
    EXPECT(prefix.has_value());
    if (prefix.has_value())
        expect_bytes({ prefix->data(), prefix->size() }, "ab"sv);
    EXPECT_EQ(buffer.retained_size(), 0u);
    EXPECT(!buffer.take_passthrough_prefix().has_value());

    EXPECT_EQ(buffer.append(bytes("efgh"sv)), Requests::ResponseBodyFilterBuffer::AppendResult::AlreadyPassingThrough);
    EXPECT_EQ(buffer.retained_size(), 0u);
    EXPECT(!buffer.finish().has_value());
}

TEST_CASE(overflow_without_prefix_and_cancellation_are_explicit)
{
    Requests::ResponseBodyFilterBuffer zero_limit(0);
    EXPECT_EQ(zero_limit.append(bytes("x"sv)), Requests::ResponseBodyFilterBuffer::AppendResult::SwitchedToPassThrough);
    auto empty_prefix = zero_limit.take_passthrough_prefix();
    EXPECT(empty_prefix.has_value());
    if (empty_prefix.has_value())
        EXPECT(empty_prefix->is_empty());

    Requests::ResponseBodyFilterBuffer cancelled(8);
    EXPECT_EQ(cancelled.append(bytes("sensitive"sv)), Requests::ResponseBodyFilterBuffer::AppendResult::SwitchedToPassThrough);
    EXPECT_EQ(cancelled.retained_size(), 0u);
    EXPECT(cancelled.cancel());
    EXPECT_EQ(cancelled.state(), Requests::ResponseBodyFilterBuffer::State::Cancelled);
    EXPECT(!cancelled.cancel());
    EXPECT(!cancelled.finish().has_value());
    EXPECT_EQ(cancelled.append(bytes("later"sv)), Requests::ResponseBodyFilterBuffer::AppendResult::Terminal);
    EXPECT(!cancelled.take_passthrough_prefix().has_value());

    Requests::ResponseBodyFilterBuffer cancel_during_buffer(16);
    EXPECT_EQ(cancel_during_buffer.append(bytes("secret"sv)), Requests::ResponseBodyFilterBuffer::AppendResult::Buffered);
    EXPECT(cancel_during_buffer.cancel());
    EXPECT_EQ(cancel_during_buffer.retained_size(), 0u);
    EXPECT(!cancel_during_buffer.finish().has_value());

    Requests::ResponseBodyFilterBuffer cancel_overflow(3);
    EXPECT_EQ(cancel_overflow.append(bytes("ab"sv)), Requests::ResponseBodyFilterBuffer::AppendResult::Buffered);
    EXPECT_EQ(cancel_overflow.append(bytes("cd"sv)), Requests::ResponseBodyFilterBuffer::AppendResult::SwitchedToPassThrough);
    EXPECT(cancel_overflow.cancel());
    EXPECT_EQ(cancel_overflow.retained_size(), 0u);
    EXPECT(!cancel_overflow.take_passthrough_prefix().has_value());
}
