/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/JsonValue.h>
#include <AK/Span.h>
#include <AK/String.h>
#include <AK/StringView.h>
#include <LibWebCommon/Downloads/DownloadPlanner.h>
#include <LibWebCommon/RustFFI.h>

namespace Web::Downloads {

static constexpr size_t MAX_PLANNER_REQUEST_BYTES = 8 * 1024 * 1024;

ErrorOr<AK::JsonValue> plan(AK::JsonValue const& request)
{
    auto serialized = request.serialized();
    if (serialized.bytes().size() > MAX_PLANNER_REQUEST_BYTES)
        return Error::from_string_literal("Download planner request exceeds the 8 MiB limit");

    String result;
    FFI::download_manager_plan(serialized.bytes(), &result, [](void* context, AK::ReadonlySpan<u8> bytes) {
        auto parsed = String::from_utf8(StringView(bytes));
        if (parsed.is_error())
            return;
        *static_cast<String*>(context) = parsed.release_value();
    });
    if (result.is_empty())
        return Error::from_string_literal("Download planner returned no response");
    return AK::JsonValue::from_string(result);
}

void plan_segments(u64 total_size, u64 next_offset, u32 maximum_connections,
    u64 minimum_size_to_split, u64 minimum_segment_size, void* context, void (*on_segment)(void*, u64, u64))
{
    FFI::download_manager_plan_segments(total_size, next_offset, maximum_connections, minimum_size_to_split,
        minimum_segment_size, context, on_segment);
}

u32 retry_backoff_ms(u32 base_delay_ms, u8 retries)
{
    return FFI::download_manager_retry_backoff_ms(base_delay_ms, retries);
}

bool range_matches(u64 expected_first, u64 expected_last, u64 first, u64 last, u64 expected_total, u64 total, bool compare_totals)
{
    return FFI::download_manager_range_matches(expected_first, expected_last, first, last, expected_total, total, compare_totals);
}

}
