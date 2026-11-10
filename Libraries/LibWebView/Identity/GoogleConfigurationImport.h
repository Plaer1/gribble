/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/Optional.h>
#include <AK/String.h>
#include <AK/Vector.h>
#include <LibWebView/Export.h>
#include <LibWebView/Identity/GoogleConfiguration.h>
#include <LibWebView/Identity/Profile.h>

namespace WebView {

enum class GoogleIdentityImportDiagnosticKind : u8 {
    SourceDiagnostic,
    SkippedProfile,
    IgnoredMetadata,
    UnsupportedSection,
    DiagnosticsTruncated,
};

struct WEBVIEW_API GoogleIdentityImportDiagnostic {
    GoogleIdentityImportDiagnosticKind kind;
    String path;
    String message;
    size_t omitted_diagnostic_count { 0 };
};

// A data-only preview. The caller retains the parsed Google source and decides whether to apply these profiles.
// This helper never mutates an IdentityPolicy or writes storage.
struct WEBVIEW_API GoogleIdentityImportPreview {
    Vector<IdentityProfile> profiles;
    Vector<GoogleIdentityImportDiagnostic> diagnostics;
};

class WEBVIEW_API GoogleConfigurationImport {
public:
    static constexpr size_t maximum_preview_profiles = 4096;
    static constexpr size_t maximum_diagnostics = 512;

    // Converts unambiguous Replace-UA rows and explicitly supported space-separated suffix rows. IDs are reproducible from source array positions and are
    // collision-resolved against the existing native profile set. Callers must still present and explicitly
    // apply the preview under their owning IdentityService revision/CAS contract.
    static ErrorOr<GoogleIdentityImportPreview> preview(GoogleIdentityConfiguration const&, ReadonlySpan<IdentityProfile> existing_profiles);
};

}
