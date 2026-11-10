/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Optional.h>
#include <AK/Span.h>
#include <AK/Types.h>
#include <AK/Vector.h>

namespace Requests {

// Bounded, all-or-nothing body retention for a future response transformation
// pipeline. This type does not inspect or transform body contents.
class ResponseBodyFilterBuffer {
public:
    enum class State {
        Buffering,
        PassThrough,
        Completed,
        Cancelled,
    };

    enum class AppendResult {
        Buffered,
        SwitchedToPassThrough,
        AlreadyPassingThrough,
        Terminal,
    };

    explicit ResponseBodyFilterBuffer(size_t maximum_bytes)
        : m_maximum_bytes(maximum_bytes)
    {
    }

    AppendResult append(ReadonlyBytes);

    // Succeeds only once, when the complete body fit under the bound.
    Optional<Vector<u8>> finish();

    // On overflow, transfers the prefix retained before the crossing chunk.
    // The caller must forward this prefix and the crossing chunk unchanged.
    Optional<Vector<u8>> take_passthrough_prefix();

    // Discards any retained bytes. Cancellation is idempotent and cannot
    // revoke a body already returned by finish().
    bool cancel();

    State state() const { return m_state; }
    size_t retained_size() const { return m_bytes.size(); }
    size_t maximum_size() const { return m_maximum_bytes; }

private:
    size_t m_maximum_bytes { 0 };
    Vector<u8> m_bytes;
    State m_state { State::Buffering };
    bool m_passthrough_prefix_taken { false };
};

}
