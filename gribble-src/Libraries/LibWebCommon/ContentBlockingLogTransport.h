/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/NumericLimits.h>
#include <AK/Optional.h>

namespace WebCommon {

enum class ContentBlockingLogAction : u8 {
    Block,
    Redirect,
    Rewrite,
    Allow,
    Noop,
};

enum class ContentBlockingLogRequestType : u8 {
    Document,
    Subdocument,
    Script,
    Image,
    Stylesheet,
    Font,
    Media,
    XMLHttpRequest,
    Other,
};

struct ContentBlockingLogTransportLimits {
    static constexpr size_t maximum_events_per_batch = 32;
    static constexpr size_t maximum_bytes_per_batch = 64 * 1024;
    static constexpr size_t maximum_url_bytes = 4 * 1024;
    static constexpr size_t maximum_attribution_bytes = 2 * 1024;
};

inline size_t content_blocking_log_event_byte_budget(size_t destination_bytes, size_t source_bytes, size_t attribution_bytes)
{
    // Sanitized URL strings are ASCII; attribution may contain controls which
    // JSON encodes as six-byte escapes. The fixed allowance covers field names,
    // numeric values, separators, and envelope punctuation.
    return destination_bytes + source_bytes + attribution_bytes * 6 + 128;
}

// Tracks pending transport limits separately from the event payload storage. A drop is
// flushable on its own, so a final invalid event is not hidden until another request.
class ContentBlockingLogBatchBudget {
public:
    bool try_queue(size_t event_bytes)
    {
        if (event_bytes > ContentBlockingLogTransportLimits::maximum_bytes_per_batch
            || m_event_count >= ContentBlockingLogTransportLimits::maximum_events_per_batch
            || m_bytes > ContentBlockingLogTransportLimits::maximum_bytes_per_batch - event_bytes)
            return false;
        ++m_event_count;
        m_bytes += event_bytes;
        return true;
    }

    void record_drop()
    {
        if (m_dropped_count < NumericLimits<u64>::max())
            ++m_dropped_count;
    }

    bool needs_flush() const { return m_event_count > 0 || m_dropped_count > 0; }
    size_t event_count() const { return m_event_count; }
    size_t bytes() const { return m_bytes; }
    u64 dropped_count() const { return m_dropped_count; }

    void clear_pending()
    {
        m_event_count = 0;
        m_bytes = 0;
        m_dropped_count = 0;
    }

private:
    size_t m_event_count { 0 };
    size_t m_bytes { 0 };
    u64 m_dropped_count { 0 };
};

// Per-page receiver guard. The browser process must first validate the batch epoch
// against the owning session; this then rejects zero and replayed batch IDs.
class ContentBlockingLogBatchSequence {
public:
    void set_epoch(u64 epoch)
    {
        if (m_epoch == epoch)
            return;
        m_epoch = epoch;
        m_last_batch_id = 0;
    }

    bool accept(u64 epoch, u64 batch_id)
    {
        if (epoch == 0 || epoch != m_epoch || batch_id == 0 || batch_id <= m_last_batch_id)
            return false;
        m_last_batch_id = batch_id;
        return true;
    }

    u64 epoch() const { return m_epoch; }
    u64 last_batch_id() const { return m_last_batch_id; }

private:
    u64 m_epoch { 0 };
    u64 m_last_batch_id { 0 };
};

class ContentBlockingLogBatchAcknowledgement {
public:
    bool begin(u64 batch_id)
    {
        if (batch_id == 0 || m_in_flight_batch_id != 0)
            return false;
        m_in_flight_batch_id = batch_id;
        return true;
    }

    bool acknowledge(u64 batch_id)
    {
        if (batch_id == 0 || batch_id != m_in_flight_batch_id)
            return false;
        m_in_flight_batch_id = 0;
        return true;
    }

    void reset() { m_in_flight_batch_id = 0; }
    u64 in_flight_batch_id() const { return m_in_flight_batch_id; }

private:
    u64 m_in_flight_batch_id { 0 };
};

// The browser accepts only monotonic cumulative Block counts for the current
// session statistics epoch. Epoch changes establish a fresh zero baseline.
class ReportedContentBlockingCountSequence {
public:
    Optional<u64> accept_delta(u64 expected_epoch, u64 epoch, u64 cumulative_count)
    {
        if (expected_epoch == 0 || epoch == 0 || epoch != expected_epoch)
            return {};

        if (m_epoch != epoch) {
            m_epoch = epoch;
            m_last_count = 0;
        }

        if (cumulative_count <= m_last_count)
            return {};

        auto delta = cumulative_count - m_last_count;
        m_last_count = cumulative_count;
        return delta;
    }

    u64 epoch() const { return m_epoch; }
    u64 last_count() const { return m_last_count; }

private:
    u64 m_epoch { 0 };
    u64 m_last_count { 0 };
};

}
