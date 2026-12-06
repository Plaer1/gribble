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
#include <LibWebCommon/Loader/DocumentIdentity.h>
#include <LibWebCommon/Loader/NavigatorCompatibilityMode.h>
#include <LibWebView/Export.h>
#include <LibWebView/Identity/Policy.h>

namespace WebView::Identity {

struct DocumentIdentityResolverInput {
    StringView url;
    Optional<i64> window_id;
    Optional<i64> tab_id;
    Optional<String> native_user_agent;
    IdentityNavigatorProperties native_navigator;
    // Existing site compatibility is carried to the caller without being
    // silently replaced by this profile resolver.
    Optional<Web::NavigatorCompatibilityMode> site_compatibility_mode;
};

struct ResolvedDocumentIdentity {
    Web::Identity::DocumentIdentity snapshot;
    IdentityProvenance provenance { IdentityProvenance::NativeFallback };
    Optional<String> matched_rule_id;
    Optional<String> diagnostic;
    Optional<Web::NavigatorCompatibilityMode> unresolved_site_compatibility_mode;
};

// What a User-Agent string implies about the navigator that reports it.
WEBVIEW_API Optional<Web::NavigatorCompatibilityMode> navigator_compatibility_mode_for_user_agent(StringView);
WEBVIEW_API Optional<StringView> navigator_platform_for_user_agent(StringView);

class WEBVIEW_API DocumentIdentityResolver {
public:
    static ErrorOr<ResolvedDocumentIdentity> resolve(IdentityPolicy const&, DocumentIdentityResolverInput const&);
};

}
