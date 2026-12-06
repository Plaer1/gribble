/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Checked.h>
#include <AK/JsonArray.h>
#include <AK/JsonValue.h>
#include <AK/Vector.h>
#include <LibHTTP/Header.h>

namespace Web::ContentBlockerDetail {

inline constexpr size_t maximum_csp_policy_count = 64;
inline constexpr size_t maximum_csp_policy_bytes = 64 * KiB;
inline constexpr size_t maximum_csp_policy_transport_bytes = 128 * KiB;

inline Vector<String> fail_closed_csp_policy()
{
    return { "default-src 'none'"_string };
}

// Decode the bounded JSON array returned by the Rust content blocker. Keep
// each value separate so duplicate CSP directives remain independent headers.
inline Vector<String> decode_csp_policy_array(StringView serialized)
{
    if (serialized.is_empty() || serialized.bytes().size() > maximum_csp_policy_transport_bytes)
        return fail_closed_csp_policy();

    auto parsed = JsonValue::from_string(serialized);
    if (parsed.is_error() || !parsed.value().is_array())
        return fail_closed_csp_policy();

    auto const& policies = parsed.value().as_array();
    if (policies.size() > maximum_csp_policy_count)
        return fail_closed_csp_policy();

    Checked<size_t> total_bytes = 0;
    Vector<String> result;
    for (auto const& value : policies.values()) {
        if (!value.is_string())
            return fail_closed_csp_policy();
        auto const& policy = value.as_string();
        if (policy.is_empty() || !HTTP::is_header_value(policy.bytes()))
            return fail_closed_csp_policy();
        total_bytes += policy.bytes().size();
        if (total_bytes.has_overflow() || total_bytes.value() > maximum_csp_policy_bytes)
            return fail_closed_csp_policy();
        result.append(policy);
    }
    return result;
}

}
