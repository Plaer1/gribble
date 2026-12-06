/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibRequests/ResponseBodyFilterBuffer.h>

namespace Requests {

ResponseBodyFilterBuffer::AppendResult ResponseBodyFilterBuffer::append(ReadonlyBytes bytes)
{
    if (m_state == State::PassThrough)
        return AppendResult::AlreadyPassingThrough;
    if (m_state != State::Buffering)
        return AppendResult::Terminal;

    // Subtract only after proving the current retained size is in range. Do
    // not copy the chunk which crosses the limit; the caller still owns it and
    // can pass it through unchanged.
    if (m_bytes.size() > m_maximum_bytes || bytes.size() > m_maximum_bytes - m_bytes.size()) {
        m_state = State::PassThrough;
        return AppendResult::SwitchedToPassThrough;
    }

    m_bytes.append(bytes.data(), bytes.size());
    return AppendResult::Buffered;
}

Optional<Vector<u8>> ResponseBodyFilterBuffer::finish()
{
    if (m_state != State::Buffering)
        return {};

    m_state = State::Completed;
    return move(m_bytes);
}

Optional<Vector<u8>> ResponseBodyFilterBuffer::take_passthrough_prefix()
{
    if (m_state != State::PassThrough || m_passthrough_prefix_taken)
        return {};

    m_passthrough_prefix_taken = true;
    return move(m_bytes);
}

bool ResponseBodyFilterBuffer::cancel()
{
    if (m_state == State::Completed || m_state == State::Cancelled)
        return false;

    m_bytes.clear();
    m_state = State::Cancelled;
    return true;
}

}
