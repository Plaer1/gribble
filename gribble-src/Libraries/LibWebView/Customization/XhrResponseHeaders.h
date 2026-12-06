/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Checked.h>
#include <AK/Optional.h>
#include <AK/Types.h>

namespace WebView::Customization {

// Response headers are serialized into both the state-2 and terminal GM XHR messages.
// Keep each representation finite and reject overflow before allocating its output buffer.
inline constexpr size_t maximum_xhr_response_headers_bytes = 64 * 1024;

inline AK::Optional<size_t> next_xhr_response_headers_serialized_size(size_t current_size, size_t name_size, size_t value_size)
{
    AK::Checked<size_t> field_size { name_size };
    field_size += 2; // ": "
    field_size += value_size;
    field_size += 2; // CRLF

    AK::Checked<size_t> total_size { current_size };
    total_size += field_size;
    if (field_size.has_overflow() || total_size.has_overflow() || total_size.value() > maximum_xhr_response_headers_bytes)
        return {};
    return total_size.value();
}

}
