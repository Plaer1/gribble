/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/JsonObject.h>
#include <AK/JsonValue.h>
#include <AK/Optional.h>
#include <AK/String.h>
#include <AK/Vector.h>
#include <LibWebView/Export.h>

namespace WebView {

enum class GoogleIdentityDiagnosticKind : u8 {
    UnknownField,
    UnconvertedSelector,
    DiagnosticsTruncated,
};

struct WEBVIEW_API GoogleIdentityDiagnostic {
    GoogleIdentityDiagnosticKind kind;
    String path;
    String message;
    size_t omitted_diagnostic_count { 0 };
};

struct WEBVIEW_API GoogleIdentityUserAgent {
    Optional<String> title;
    Optional<String> user_agent;
    Optional<String> vendor;
    Optional<String> badge;
    Optional<bool> managed_schema_append;
    Optional<bool> append_to_default_ua;
    Optional<bool> is_preset;
    Optional<String> group;
    Optional<bool> is_managed;
    Optional<String> key;
    JsonObject source_fields;
};

struct WEBVIEW_API GooglePermanentSpoof {
    Optional<String> domain_pattern;
    Optional<GoogleIdentityUserAgent> user_agent;
    Optional<String> group;
    Optional<bool> is_managed;
    Optional<String> key;
    JsonObject source_fields;
};

struct WEBVIEW_API GoogleOtherSettings {
    Optional<bool> hotlist_enabled;
    Optional<bool> spoof_override;
    Optional<bool> spoof_per_tab;
    Optional<bool> send_errors;
    JsonObject source_fields;
};

struct WEBVIEW_API GoogleEditRights {
    Optional<bool> user_agents;
    Optional<bool> permanent_spoofs;
    Optional<bool> other_settings;
    JsonObject source_fields;
};

class WEBVIEW_API GoogleIdentityConfiguration {
public:
    static size_t constexpr maximum_document_bytes = 8 * 1024 * 1024;
    static size_t constexpr maximum_user_agents = 4096;
    static size_t constexpr maximum_permanent_spoofs = 10'000;
    static size_t constexpr maximum_string_bytes = 64 * 1024;
    static size_t constexpr maximum_nesting_depth = 32;
    static size_t constexpr maximum_diagnostics = 256;

    static ErrorOr<GoogleIdentityConfiguration> parse(StringView);
    ErrorOr<String> serialize() const;

    Optional<Vector<GoogleIdentityUserAgent>> const& user_agents() const { return m_user_agents; }
    Optional<Vector<GooglePermanentSpoof>> const& permanent_spoofs() const { return m_permanent_spoofs; }
    Optional<GoogleOtherSettings> const& other_settings() const { return m_other_settings; }
    Optional<GoogleEditRights> const& edit_rights() const { return m_edit_rights; }
    Vector<GoogleIdentityDiagnostic> const& diagnostics() const { return m_diagnostics; }

    GoogleIdentityConfiguration(GoogleIdentityConfiguration&&) = default;
    GoogleIdentityConfiguration& operator=(GoogleIdentityConfiguration&&) = default;

private:
    GoogleIdentityConfiguration() = default;

    JsonObject m_source_document;
    Optional<Vector<GoogleIdentityUserAgent>> m_user_agents;
    Optional<Vector<GooglePermanentSpoof>> m_permanent_spoofs;
    Optional<GoogleOtherSettings> m_other_settings;
    Optional<GoogleEditRights> m_edit_rights;
    Vector<GoogleIdentityDiagnostic> m_diagnostics;
};

}
