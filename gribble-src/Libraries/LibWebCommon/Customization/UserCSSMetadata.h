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
#include <LibWebCommon/Export.h>

namespace Web::Customization {

struct WEBCOMMON_API SourceRange {
    size_t start { 0 };
    size_t end { 0 };
};

enum class UserCSSPreprocessor : u8 {
    Default,
    Uso,
    Stylus,
    Less,
};

enum class UserCSSVariableType : u8 {
    Text,
    Color,
    Checkbox,
    Select,
    Image,
    Number,
    Range,
};

enum class UserCSSDiagnosticSeverity : u8 {
    Error,
    Warning,
};

struct WEBCOMMON_API UserCSSDiagnostic {
    UserCSSDiagnosticSeverity severity { UserCSSDiagnosticSeverity::Error };
    String code;
    String message;
    size_t line { 0 };
    size_t source_offset { 0 };
};

struct WEBCOMMON_API UserCSSDirective {
    String key;
    String value;
    size_t line { 0 };
    SourceRange source_range;
};

struct WEBCOMMON_API UserCSSSelectOption {
    String name;
    String label;
    String value;
    bool is_default { false };
    size_t line { 0 };
};

struct WEBCOMMON_API UserCSSVariable {
    UserCSSVariableType type { UserCSSVariableType::Text };
    String name;
    String label;
    String default_value {};
    Vector<UserCSSSelectOption> options {};
    Optional<double> minimum {};
    Optional<double> maximum {};
    Optional<double> step {};
    Optional<String> unit {};
    size_t line { 0 };
    SourceRange source_range;
};

struct WEBCOMMON_API UserCSSMetadata {
    Optional<String> name;
    Optional<String> name_space;
    Optional<String> version;
    Optional<String> description;
    Optional<String> author;
    Optional<String> license;
    Optional<URL::URL> homepage_url;
    Optional<URL::URL> update_url;
    Optional<URL::URL> support_url;
    UserCSSPreprocessor preprocessor { UserCSSPreprocessor::Default };
    bool preprocessor_was_specified { false };
    Vector<UserCSSDirective> directives {};
    Vector<UserCSSDirective> unknown_directives {};
    Vector<UserCSSVariable> variables {};
    SourceRange metadata_comment_range {};
};

struct WEBCOMMON_API UserCSSMetadataParseResult {
    Optional<UserCSSMetadata> metadata;
    Vector<UserCSSDiagnostic> diagnostics {};

    bool is_valid() const
    {
        return metadata.has_value() && !diagnostics.contains([](auto const& diagnostic) { return diagnostic.severity == UserCSSDiagnosticSeverity::Error; });
    }
};

// Parses only the bounded UserCSS metadata comment. Source bytes outside the returned metadata
// comment range remain owned by the caller and are never rewritten by this parser.
WEBCOMMON_API UserCSSMetadataParseResult parse_usercss_metadata(StringView source);
WEBCOMMON_API bool is_complete_usercss_metadata_comment(StringView source);

}
