/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/HashMap.h>
#include <AK/Optional.h>
#include <AK/String.h>
#include <AK/StringView.h>
#include <AK/Vector.h>
#include <LibWebView/Export.h>

namespace WebView::ContentBlocking {

enum class ScriptletSubscriptionAuthority : u8 {
    Untrusted,
    VerifiedUBlockOrigin,
    VerifiedBrave,
};

struct WEBVIEW_API ApprovedScriptletResource {
    String name;
    Vector<String> aliases;
    u8 required_permissions { 0 };
    u8 minimum_arguments { 0 };
    u8 maximum_arguments { 0 };
    size_t maximum_argument_bytes { 0 };
};

struct WEBVIEW_API ScriptletInvocation {
    String canonical_resource_name;
    Vector<String> arguments;
};

enum class ScriptletAdmissionOutcome : u8 {
    Admitted,
    SuppressedByException,
    UnapprovedResource,
    InsufficientTrust,
    InvalidTrustMetadata,
    InvalidArguments,
};

struct WEBVIEW_API ScriptletAdmissionDecision {
    ScriptletAdmissionOutcome outcome { ScriptletAdmissionOutcome::UnapprovedResource };
    Optional<ScriptletInvocation> invocation;
    Optional<String> diagnostic;
};

// Catalog inputs must come from browser-reviewed, packaged resource metadata,
// never from subscription/filter text. This component returns data only and
// has no JavaScript renderer or execution path.
class WEBVIEW_API ScriptletAdmission {
public:
    static constexpr size_t maximum_resources = 512;
    static constexpr size_t maximum_aliases_per_resource = 16;
    static constexpr size_t maximum_name_bytes = 128;
    static constexpr size_t maximum_arguments = 16;
    static constexpr size_t maximum_argument_bytes = 1024;
    static constexpr size_t maximum_total_argument_bytes = 4096;

    static ErrorOr<ScriptletAdmission> create(ReadonlySpan<ApprovedScriptletResource> browser_approved_resources);

    ScriptletAdmission(ScriptletAdmission&&) = default;
    ScriptletAdmission& operator=(ScriptletAdmission&&) = default;

    ScriptletAdmissionDecision admit(StringView resource_name, ReadonlySpan<String> arguments, ScriptletSubscriptionAuthority authority, u8 browser_granted_subscription_permissions = 0, bool exception_matched = false) const;

private:
    ScriptletAdmission() = default;
    Vector<ApprovedScriptletResource> m_resources;
    HashMap<String, size_t> m_name_to_resource;
};

}
