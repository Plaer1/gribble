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
    struct ProfileMapping {
        String user_agent;
        String profile_id;
    };
    Vector<ProfileMapping> profile_mappings;
};

struct WEBVIEW_API RayIdentityBackupPreview {
    IdentityPolicyConfiguration proposed_configuration;
    Vector<RayIdentityImportDiagnostic> diagnostics;
    size_t appended_profile_count { 0 };
    bool has_changes { false };
};

struct WEBVIEW_API RayIdentityBackupExport {
    String json;
    Vector<RayIdentityImportDiagnostic> diagnostics;
    size_t profile_count { 0 };
    size_t selector_count { 0 };
};

class WEBVIEW_API RayConfigurationImport {
public:
    static constexpr size_t maximum_document_bytes = 8 * 1024 * 1024;
    static constexpr size_t maximum_profiles = 4096;
    static constexpr size_t maximum_diagnostics = 512;
    static constexpr size_t maximum_user_agent_bytes = 4096;

    static ErrorOr<RayIdentityImportPreview> preview(StringView, IdentityPolicyConfiguration const& current);
    static ErrorOr<RayIdentityBackupPreview> preview_backup(StringView, IdentityPolicyConfiguration const& current);
    static ErrorOr<RayIdentityBackupExport> export_supported_backup(IdentityPolicyConfiguration const&);
};

}
