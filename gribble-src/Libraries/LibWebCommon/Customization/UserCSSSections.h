/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/Noncopyable.h>
#include <AK/Optional.h>
#include <AK/OwnPtr.h>
#include <AK/Span.h>
#include <AK/String.h>
#include <AK/Vector.h>
#include <LibURL/URL.h>
#include <LibWebCommon/Customization/UserCSSMetadata.h>

namespace Web::Customization {

enum class UserCSSSectionConditionKind : u8 {
    Url,
    UrlPrefix,
    Domain,
    Regexp,
};

struct WEBCOMMON_API UserCSSSectionCondition {
    UserCSSSectionConditionKind kind { UserCSSSectionConditionKind::Url };
    String value;
    SourceRange source_range {};
    size_t line { 0 };
    bool domain_matches_subdomains { false };
};

struct WEBCOMMON_API UserCSSSection {
    SourceRange source_range {};
    Vector<UserCSSSectionCondition> conditions {};
    size_t line { 0 };
};

struct WEBCOMMON_API UserCSSSectionDiagnostic {
    String code;
    String message;
    size_t line { 0 };
    size_t source_offset { 0 };
};

// Owns its source so the byte ranges remain valid for the lifetime of the parsed section set.
class WEBCOMMON_API UserCSSSectionSet {
    AK_MAKE_NONCOPYABLE(UserCSSSectionSet);

public:
    static constexpr size_t maximum_source_bytes = 2 * 1024 * 1024;
    static constexpr size_t maximum_sections = 4096;
    static constexpr size_t maximum_conditions_per_section = 256;
    static constexpr size_t maximum_total_conditions = 8192;
    static constexpr size_t maximum_regex_bytes = 2 * 1024;

    static ErrorOr<UserCSSSectionSet> parse(String source, Optional<SourceRange> metadata_range = {});

    UserCSSSectionSet(UserCSSSectionSet&&);
    ~UserCSSSectionSet();

    String const& source() const;
    ReadonlySpan<UserCSSSection const> sections() const;
    ReadonlySpan<UserCSSSectionDiagnostic const> diagnostics() const;
    bool is_valid() const;

    // Conditions within one section are ORed. Empty-condition sections are global CSS.
    // Regex execution-limit exhaustion returns an error so callers can fail closed.
    ErrorOr<bool> matches_section(size_t section_index, URL::URL const&) const;

private:
    struct Impl;
    explicit UserCSSSectionSet(OwnPtr<Impl>);
    OwnPtr<Impl> m_impl;
};

}
