/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/JsonValue.h>
#include <AK/Types.h>
#include <LibWebCommon/Export.h>

namespace Web::Downloads {

// Pure, bounded transformation API. It never performs network or filesystem I/O.
WEBCOMMON_API ErrorOr<AK::JsonValue> plan(AK::JsonValue const& request);

// The callback receives inclusive offsets, synchronously and in file order.
WEBCOMMON_API void plan_segments(u64 total_size, u64 next_offset, u32 maximum_connections,
    u64 minimum_size_to_split, u64 minimum_segment_size, void* context, void (*on_segment)(void*, u64, u64));

WEBCOMMON_API u32 retry_backoff_ms(u32 base_delay_ms, u8 retries);
WEBCOMMON_API bool range_matches(u64 expected_first, u64 expected_last, u64 first, u64 last, u64 expected_total, u64 total, bool compare_totals);

}
