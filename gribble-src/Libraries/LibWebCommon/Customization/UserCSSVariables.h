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
    bool allows_safe_png_url { false };
};

struct WEBCOMMON_API UserCSSResolvedVariables {
    Vector<UserCSSResolvedVariable> variables;
    String css_custom_properties;
};

// Missing overrides use metadata defaults. Select/image inputs are option names; output values
// are option values. Image options are restricted to a single safe PNG data URL component.
// Invalid or unknown overrides reject the entire result.
WEBCOMMON_API ErrorOr<UserCSSResolvedVariables> resolve_usercss_variable_values(ReadonlySpan<UserCSSVariable>, ReadonlySpan<UserCSSVariableOverride> = {});

// Resolves bounded USO placeholders and returns metadata-stripped, policy-checked CSS. This is
// intentionally separate from component-mode variable bindings: USO text/select values are CSS
// snippets, not custom-property values.
WEBCOMMON_API ErrorOr<String> preprocess_usercss_uso(StringView original_source, ReadonlySpan<UserCSSVariableOverride> = {});

}
