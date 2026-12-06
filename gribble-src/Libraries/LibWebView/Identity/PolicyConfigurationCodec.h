/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/String.h>
#include <AK/StringView.h>
#include <LibWebView/Export.h>
#include <LibWebView/Identity/Policy.h>

namespace WebView {

class WEBVIEW_API IdentityPolicyConfigurationCodec {
public:
    static constexpr size_t maximum_document_bytes = 8 * 1024 * 1024;

    static ErrorOr<String> encode(IdentityPolicyConfiguration const&);
    static ErrorOr<IdentityPolicyConfiguration> decode(StringView);
};

}
