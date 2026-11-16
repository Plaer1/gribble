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

}
