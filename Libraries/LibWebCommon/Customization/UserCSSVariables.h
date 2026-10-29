/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/Span.h>
#include <AK/String.h>
#include <AK/Vector.h>
#include <LibWebCommon/Customization/UserCSSMetadata.h>

namespace Web::Customization {

struct WEBCOMMON_API UserCSSVariableOverride {
    String name;
    String value;
};

struct WEBCOMMON_API UserCSSResolvedVariable {
    String name;
    String value;
};

struct WEBCOMMON_API UserCSSResolvedVariables {
    Vector<UserCSSResolvedVariable> variables;
    String css_custom_properties;
};

// Missing overrides use metadata defaults. Select inputs are option names; output values
// are option values. Invalid or unknown overrides reject the entire result.
WEBCOMMON_API ErrorOr<UserCSSResolvedVariables> resolve_usercss_variable_values(ReadonlySpan<UserCSSVariable>, ReadonlySpan<UserCSSVariableOverride> = {});

}
