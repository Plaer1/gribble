/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/StringView.h>
#include <LibWebCommon/Export.h>

namespace Web::Customization {

enum class UserCSSResourcePolicyViolation : u8 {
    SourceTooLarge,
    Import,
    ExternalURL,
    ResourceFunction,
    UnresolvedVariable,
    EscapeOutsideString,
    UnterminatedString,
    UnterminatedComment,
    ResourceUsageOverflow,
};

struct WEBCOMMON_API UserCSSResourcePolicyError {
    UserCSSResourcePolicyViolation violation;
    size_t offset { 0 };
};

struct WEBCOMMON_API UserCSSResourceUsage {
    // Count each validated url() occurrence; duplicate data URLs are charged separately.
    u64 png_occurrences { 0 };
    u64 decoded_png_file_bytes { 0 };
    // Conservative estimate: 16 bytes per IHDR pixel; not a process-RSS measurement.
    u64 estimated_expansion_bytes { 0 };
};

// Per-candidate-document accounting. A charge either updates all counters or none.
struct WEBCOMMON_API UserCSSResourceBudget {
    static constexpr u64 maximum_png_occurrences = 128;
    static constexpr u64 maximum_decoded_png_file_bytes = 8 * 1024 * 1024;
    static constexpr u64 maximum_estimated_expansion_bytes = 64 * 1024 * 1024;

    bool try_charge(UserCSSResourceUsage const&);

    u64 png_occurrences { 0 };
    u64 decoded_png_file_bytes { 0 };
    u64 estimated_expansion_bytes { 0 };
};

WEBCOMMON_API StringView user_css_resource_policy_violation_message(UserCSSResourcePolicyViolation);

// Conservative, side-effect-free pre-injection gate for user styles. It skips comments and strings,
// rejects @import, unresolved var() substitution, resource-bearing image functions, and escapes outside strings, and admits url()
// only for a strictly quoted, bounded base64 PNG data URL with an exact MIME and bounded IHDR dimensions.
// All external URLs, SVG/HTML data, CSS escapes, and ambiguous forms fail closed. This remains a bounded
// stopgap scanner until a shared CSS-AST validator lands; callers must treat this policy as the boundary.
WEBCOMMON_API ErrorOr<void, UserCSSResourcePolicyError> check_user_css_resource_policy(StringView css);
WEBCOMMON_API ErrorOr<UserCSSResourceUsage, UserCSSResourcePolicyError> check_user_css_resource_policy_and_measure_usage(StringView css);

// Accepts exactly one quoted `url()` component whose URL passes the same strict PNG data-URL
// validation as the final stylesheet policy. This is intended for metadata-owned image options.
WEBCOMMON_API bool is_safe_user_css_png_image_component_value(StringView value);

}
