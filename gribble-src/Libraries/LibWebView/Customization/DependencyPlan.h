/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Optional.h>
#include <AK/String.h>
#include <AK/Vector.h>
#include <LibURL/URL.h>
#include <LibWebView/Customization/UserscriptMetadata.h>
#include <LibWebView/Export.h>

namespace WebView::Customization {

enum class DependencyKind : u8 {
    Require,
    Resource,
};

struct WEBVIEW_API DependencyIntegrity {
    String algorithm;
    String digest;
};

struct WEBVIEW_API PlannedDependency {
    DependencyKind kind { DependencyKind::Require };
    size_t declaration_index { 0 };
    size_t source_line { 0 };
    Optional<String> resource_name;
    URL::URL url;
    // No integrity syntax is currently documented by the pinned manager references. This remains
    // empty for standard URL directives; integrity-like extra tokens are rejected, never ignored.
    Optional<DependencyIntegrity> integrity;
};

struct WEBVIEW_API DependencyPlanDiagnostic {
    String code;
    String message;
    size_t source_line { 0 };
};

struct WEBVIEW_API DependencyPlanResult {
    Vector<PlannedDependency> dependencies;
    Vector<DependencyPlanDiagnostic> diagnostics;
    bool valid { false };
};

// Produces an ordered, validated data plan only. It performs no fetching, storage, promotion,
// execution, or capability approval.
WEBVIEW_API DependencyPlanResult build_dependency_plan(Metadata const&);

}
