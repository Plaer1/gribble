/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/String.h>
#include <AK/Vector.h>
#include <LibWebView/Export.h>
#include <LibWebView/Identity/Policy.h>

namespace WebView {

struct WEBVIEW_API RayIdentityImportDiagnostic {
    String path;
    String message;
};

struct WEBVIEW_API RayIdentityImportPreview {
    Vector<IdentityProfile> profiles;
    Vector<RayIdentityImportDiagnostic> diagnostics;
};

class WEBVIEW_API RayConfigurationImport {
public:
    static constexpr size_t maximum_document_bytes = 8 * 1024 * 1024;
    static constexpr size_t maximum_profiles = 4096;
    static constexpr size_t maximum_diagnostics = 512;
    static constexpr size_t maximum_user_agent_bytes = 4096;

    static ErrorOr<RayIdentityImportPreview> preview(StringView, IdentityPolicyConfiguration const& current);
};

}
