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
#include <LibWebCommon/Customization/UserCSSMetadata.h>
#include <LibWebView/Export.h>

namespace WebView::Customization {

enum class RunAt : u8 {
    DocumentStart,
    DocumentEnd,
    Idle,
};

enum class RunAtDefault : u8 {
    VMStyleDocumentEnd,
};

enum class DiagnosticSeverity : u8 {
    Error,
    Warning,
};

struct WEBVIEW_API Directive {
    String name;
    String value;
    size_t line { 0 };
};

struct WEBVIEW_API LocalizedText {
    String locale;
    String value;
    size_t line { 0 };
};

struct WEBVIEW_API Resource {
    String name;
    URL::URL url;
    size_t line { 0 };
};

struct WEBVIEW_API Diagnostic {
    DiagnosticSeverity severity { DiagnosticSeverity::Error };
    String code;
    String message;
    size_t line { 0 };
};

struct WEBVIEW_API Metadata {
    Vector<Directive> raw_directives;
    Vector<Directive> unknown_directives;
    Optional<String> name;
    Vector<LocalizedText> localized_names;
    Optional<String> description;
    Vector<LocalizedText> localized_descriptions;
    Optional<String> name_space;
    Optional<String> version;
    Optional<String> license;
    Optional<String> author;
    Vector<String> includes;
    Vector<String> matches;
    Vector<String> excludes;
    Vector<String> exclude_matches;
    RunAt run_at { RunAt::DocumentEnd };
    RunAtDefault run_at_default { RunAtDefault::VMStyleDocumentEnd };
    bool run_at_was_specified { false };
    bool noframes { false };
    Vector<String> grants;
    bool grants_none { false };
    Vector<String> connects;
    Vector<URL::URL> require_urls;
    Vector<Resource> resources;
    Optional<URL::URL> update_url;
    Optional<URL::URL> download_url;
    Optional<URL::URL> icon_url;
    Optional<URL::URL> homepage_url;
    Optional<URL::URL> support_url;
};

struct WEBVIEW_API ParseResult {
    Optional<Metadata> metadata;
    Optional<Web::Customization::SourceRange> metadata_comment_range;
    Vector<Directive> raw_directives;
    Vector<Diagnostic> diagnostics;

    bool is_valid() const { return metadata.has_value(); }
};

// A supplied base URL is used only to resolve relative URL directives. No network access occurs.
WEBVIEW_API ParseResult parse_userscript_metadata(StringView source, Optional<URL::URL> base_url = {});

}
