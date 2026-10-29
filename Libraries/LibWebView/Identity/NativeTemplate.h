/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/Optional.h>
#include <AK/String.h>
#include <AK/StringView.h>
#include <LibWebView/Export.h>
#include <LibWebView/Identity/Profile.h>

namespace WebView::Identity {

struct NativeTemplateProperties {
    Optional<String> user_agent;
    IdentityNavigatorProperties navigator;
};

enum class NativeTemplateMode : u8 {
    Expanded,
    Empty,
};

struct NativeTemplateResult {
    NativeTemplateMode mode { NativeTemplateMode::Expanded };
    String user_agent;
};

// Declarative implementation of Ray's ${property} native navigator template
// form. It deliberately supports only the native scalar properties below.
class WEBVIEW_API NativeTemplate {
public:
    static constexpr size_t maximum_template_bytes = 16 * 1024;
    static constexpr size_t maximum_output_bytes = 64 * 1024;
    static constexpr size_t maximum_property_bytes = 4096;
    static constexpr size_t maximum_placeholders = 256;

    static ErrorOr<NativeTemplateResult> expand(StringView, NativeTemplateProperties const&);
};

}
