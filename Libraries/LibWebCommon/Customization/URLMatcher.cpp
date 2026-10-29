/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/CharacterTypes.h>
#include <AK/StringBuilder.h>
#include <AK/Utf16String.h>
#include <AK/kmalloc.h>
#include <LibRegex/ECMAScriptRegex.h>
#include <LibURL/Host.h>
#include <LibURL/Parser.h>
#include <LibWebCommon/Customization/URLMatcher.h>

namespace Web::Customization {

static constexpr size_t MAX_PATTERN_COUNT = 4096;
static constexpr size_t MAX_PATTERN_BYTES = 8 * 1024;
static constexpr size_t MAX_TOTAL_PATTERN_BYTES = 1024 * 1024;
static constexpr size_t MAX_URL_BYTES = 1024 * 1024;
static constexpr size_t MAX_COMPARISON_BUDGET = 4 * 1024 * 1024;

static String validation_error(StringView category, size_t index, StringView reason)
{
    return MUST(String::formatted("Invalid {} pattern at index {}: {}", category, index, reason));
}

static bool is_supported_scheme(StringView scheme)
{
    return scheme == "http"sv || scheme == "https"sv || scheme == "file"sv || scheme == "ftp"sv;
}

static bool is_supported_url(URL::URL const& url)
{
    return is_supported_scheme(url.scheme());
}

static u8 ascii_lowercase(u8 character)
{
    if (character >= 'A' && character <= 'Z')
        return character - 'A' + 'a';
    return character;
}

struct EvaluationBudget {
    size_t remaining { MAX_COMPARISON_BUDGET };

    ErrorOr<void> consume(size_t amount = 1)
    {
        if (amount > remaining)
            return Error::from_string_literal("URL matcher comparison budget exceeded");
        remaining -= amount;
        return {};
    }
};

static ErrorOr<bool> glob_matches(StringView pattern, StringView input, bool ignore_ascii_case, EvaluationBudget& budget)
{
    if (pattern == "*"sv)
        return true;
    size_t pattern_index = 0;
    size_t input_index = 0;
    Optional<size_t> last_star_index;
    size_t last_star_input_index = 0;

    auto equal = [&](char left, char right) {
        auto left_byte = static_cast<u8>(left);
        auto right_byte = static_cast<u8>(right);
        return ignore_ascii_case ? ascii_lowercase(left_byte) == ascii_lowercase(right_byte) : left_byte == right_byte;
    };

    while (input_index < input.length()) {
        TRY(budget.consume());
        if (pattern_index < pattern.length() && pattern[pattern_index] == '*') {
            last_star_index = pattern_index++;
            last_star_input_index = input_index;
            continue;
        }
        if (pattern_index < pattern.length() && equal(pattern[pattern_index], input[input_index])) {
            ++pattern_index;
            ++input_index;
            continue;
        }
        if (last_star_index.has_value()) {
            pattern_index = *last_star_index + 1;
            input_index = ++last_star_input_index;
            continue;
        }
        return false;
    }

    while (pattern_index < pattern.length() && pattern[pattern_index] == '*')
        ++pattern_index;
    return pattern_index == pattern.length();
}

enum class SchemeKind : u8 {
    AnyHttpOrHttps,
    Http,
    Https,
    File,
    Ftp,
};

enum class HostKind : u8 {
    Any,
    Exact,
    WildcardSuffix,
    Empty,
};

struct StructuralPattern {
    bool all_urls { false };
    SchemeKind scheme { SchemeKind::Http };
    HostKind host_kind { HostKind::Exact };
    String host {};
    Optional<u16> explicit_port {};
    bool any_port { true };
    String path_query {};
};

enum class TextPatternKind : u8 {
    Glob,
    Regex,
};

struct TextPattern {
    TextPatternKind kind { TextPatternKind::Glob };
    String source {};
    Optional<regex::ECMAScriptRegex> regex {};
};

struct URLMatcher::Impl {
    AK_ALLOC_WITH_KMALLOC;

    Vector<StructuralPattern> matches;
    Vector<TextPattern> includes;
    Vector<StructuralPattern> exclude_matches;
    Vector<TextPattern> excludes;
    bool noframes { false };
    bool has_positive_patterns { false };
};

static Optional<u16> parse_port(StringView value)
{
    if (value.is_empty())
        return {};
    if (value.length() > 1 && value[0] == '0')
        return {};
    for (auto character : value) {
        if (!is_ascii_digit(character))
            return {};
    }
    auto port = value.to_number<u16>();
    if (!port.has_value())
        return {};
    return port;
}

struct NormalizedHost {
    String value;
};

static ErrorOr<NormalizedHost, String> normalize_host(StringView host, StringView category, size_t pattern_index)
{
    if (host.is_empty())
        return validation_error(category, pattern_index, "host is empty"sv);
    for (auto character : host) {
        if (is_ascii_control(character) || character == ' ' || character == '/' || character == '\\' || character == '?' || character == '#' || character == '@' || character == '*')
            return validation_error(category, pattern_index, "host contains an invalid character"sv);
    }
    auto parsed_host = URL::Parser::parse_host(host);
    if (!parsed_host.has_value() || parsed_host->is_empty_host())
        return validation_error(category, pattern_index, "host is invalid"sv);
    return NormalizedHost { parsed_host->serialize() };
}

static ErrorOr<StructuralPattern, String> parse_structural_pattern(StringView source, StringView category, size_t pattern_index)
{
    if (source == "<all_urls>"sv)
        return StructuralPattern { .all_urls = true };
    if (source.is_empty() || source.bytes().size() > MAX_PATTERN_BYTES)
        return validation_error(category, pattern_index, "pattern is empty or exceeds 8 KiB"sv);

    auto scheme_separator = source.find("://"sv);
    if (!scheme_separator.has_value())
        return validation_error(category, pattern_index, "expected scheme://host/path"sv);
    auto scheme_text = source.substring_view(0, *scheme_separator).to_ascii_lowercase_string();
    SchemeKind scheme;
    if (scheme_text == "*"sv)
        scheme = SchemeKind::AnyHttpOrHttps;
    else if (scheme_text == "http"sv)
        scheme = SchemeKind::Http;
    else if (scheme_text == "https"sv)
        scheme = SchemeKind::Https;
    else if (scheme_text == "file"sv)
        scheme = SchemeKind::File;
    else if (scheme_text == "ftp"sv)
        scheme = SchemeKind::Ftp;
    else
        return validation_error(category, pattern_index, "unsupported scheme"sv);

    auto remainder = source.substring_view(*scheme_separator + 3);
    auto authority_end = remainder.find_any_of("/?#"sv).value_or(remainder.length());
    auto authority = remainder.substring_view(0, authority_end);
    auto suffix = remainder.substring_view(authority_end);
    if (authority.contains('@'))
        return validation_error(category, pattern_index, "credentials are not allowed"sv);
    if (suffix.contains('#'))
        return validation_error(category, pattern_index, "fragments are not part of URL match patterns"sv);

    String path_query;
    if (suffix.is_empty())
        return validation_error(category, pattern_index, "path is required"sv);
    if (suffix.starts_with('?'))
        path_query = MUST(String::formatted("/{}", suffix));
    else if (suffix.starts_with('/'))
        path_query = MUST(String::from_utf8(suffix));
    else
        return validation_error(category, pattern_index, "path must start with '/' or '?'"sv);

    StringView host_text = authority;
    Optional<StringView> port_text;
    if (authority.starts_with('[')) {
        auto closing_bracket = authority.find(']');
        if (!closing_bracket.has_value())
            return validation_error(category, pattern_index, "IPv6 host must be bracketed"sv);
        host_text = authority.substring_view(0, *closing_bracket + 1);
        auto port_suffix = authority.substring_view(*closing_bracket + 1);
        if (!port_suffix.is_empty()) {
            if (!port_suffix.starts_with(':'))
                return validation_error(category, pattern_index, "invalid port delimiter"sv);
            port_text = port_suffix.substring_view(1);
        }
    } else if (auto colon = authority.find(':'); colon.has_value()) {
        if (authority.find(':', *colon + 1).has_value())
            return validation_error(category, pattern_index, "IPv6 host must be bracketed"sv);
        host_text = authority.substring_view(0, *colon);
        port_text = authority.substring_view(*colon + 1);
    }

    StructuralPattern result { .scheme = scheme, .path_query = move(path_query) };
    if (port_text.has_value()) {
        if (scheme == SchemeKind::File)
            return validation_error(category, pattern_index, "file patterns cannot specify a port"sv);
        if (*port_text == "*"sv) {
            result.any_port = true;
        } else {
            auto port = parse_port(*port_text);
            if (!port.has_value())
                return validation_error(category, pattern_index, "port must be '*' or a decimal port from 0 to 65535"sv);
            result.explicit_port = *port;
            result.any_port = false;
        }
    }

    if (host_text.is_empty()) {
        if (scheme != SchemeKind::File)
            return validation_error(category, pattern_index, "only file patterns may have an empty host"sv);
        result.host_kind = HostKind::Empty;
        return result;
    }
    if (host_text.ends_with(".tld"sv))
        return validation_error(category, pattern_index, "the VM .tld public-suffix extension is unsupported"sv);
    if (host_text == "*"sv) {
        result.host_kind = HostKind::Any;
        return result;
    }
    if (host_text.starts_with("*."sv)) {
        result.host_kind = HostKind::WildcardSuffix;
        auto normalized = TRY(normalize_host(host_text.substring_view(2), category, pattern_index));
        auto suffix_host = URL::Parser::parse_host(host_text.substring_view(2));
        if (!suffix_host.has_value() || !suffix_host->is_domain())
            return validation_error(category, pattern_index, "wildcard suffix must be a domain name"sv);
        result.host = move(normalized.value);
        return result;
    }
    if (host_text.contains('*'))
        return validation_error(category, pattern_index, "wildcards are supported only as '*' or a leading '*.suffix' host"sv);

    result.host_kind = HostKind::Exact;
    auto normalized = TRY(normalize_host(host_text, category, pattern_index));
    result.host = move(normalized.value);
    return result;
}

static ErrorOr<TextPattern, String> compile_text_pattern(String const& source, StringView category, size_t pattern_index)
{
    auto view = source.bytes_as_string_view();
    if (view.is_empty() || view.bytes().size() > MAX_PATTERN_BYTES)
        return validation_error(category, pattern_index, "pattern is empty or exceeds 8 KiB"sv);
    bool starts_with_slash = view.starts_with('/');
    bool ends_with_slash = view.ends_with('/');
    if (starts_with_slash && !ends_with_slash)
        return validation_error(category, pattern_index, "regular expression must be enclosed in '/' delimiters"sv);
    if (starts_with_slash && view.length() < 2)
        return validation_error(category, pattern_index, "regular expression delimiter is incomplete"sv);
    if (!starts_with_slash) {
        if (view.contains(".tld/"sv))
            return validation_error(category, pattern_index, "the VM .tld public-suffix extension is unsupported"sv);
        return TextPattern { .kind = TextPatternKind::Glob, .source = source };
    }

    auto expression_text = view.substring_view(1, view.length() - 2);
    auto utf16_expression = Utf16String::from_utf8(expression_text);
    auto compiled = regex::ECMAScriptRegex::compile(utf16_expression, { .ignore_case = true });
    if (compiled.is_error())
        return validation_error(category, pattern_index, "ECMAScript regular expression is invalid"sv);
    return TextPattern { .kind = TextPatternKind::Regex, .source = source, .regex = compiled.release_value() };
}

static bool scheme_matches(SchemeKind expected, StringView actual)
{
    switch (expected) {
    case SchemeKind::AnyHttpOrHttps:
        return actual == "http"sv || actual == "https"sv;
    case SchemeKind::Http:
        return actual == "http"sv;
    case SchemeKind::Https:
        return actual == "https"sv;
    case SchemeKind::File:
        return actual == "file"sv;
    case SchemeKind::Ftp:
        return actual == "ftp"sv;
    }
    VERIFY_NOT_REACHED();
}

static bool host_matches(StructuralPattern const& pattern, URL::URL const& url)
{
    auto actual_host = url.serialized_host();
    switch (pattern.host_kind) {
    case HostKind::Any:
        return true;
    case HostKind::Empty:
        return actual_host.is_empty();
    case HostKind::Exact:
        return actual_host == pattern.host;
    case HostKind::WildcardSuffix:
        if (actual_host == pattern.host)
            return true;
        if (actual_host.length() <= pattern.host.byte_count())
            return false;
        auto suffix_start = actual_host.length() - pattern.host.byte_count();
        return actual_host.substring_view(suffix_start) == pattern.host && actual_host[suffix_start - 1] == '.';
    }
    VERIFY_NOT_REACHED();
}

static String path_and_query(URL::URL const& url)
{
    StringBuilder builder;
    builder.append(url.serialize_path());
    if (auto query = url.query(); query.has_value()) {
        builder.append('?');
        builder.append(*query);
    }
    return MUST(builder.to_string());
}

static ErrorOr<bool> structural_pattern_matches(StructuralPattern const& pattern, URL::URL const& url, StringView actual_path_query, EvaluationBudget& budget)
{
    if (!is_supported_url(url))
        return false;
    if (pattern.all_urls)
        return true;
    if (!scheme_matches(pattern.scheme, url.scheme()) || !host_matches(pattern, url))
        return false;
    if (!pattern.any_port && url.port_or_default() != *pattern.explicit_port)
        return false;
    return TRY(glob_matches(pattern.path_query.bytes_as_string_view(), actual_path_query, false, budget));
}

static ErrorOr<bool> text_pattern_matches(TextPattern const& pattern, StringView url_text, Utf16String const& utf16_url, EvaluationBudget& budget)
{
    if (pattern.kind == TextPatternKind::Glob)
        return TRY(glob_matches(pattern.source.bytes_as_string_view(), url_text, true, budget));
    TRY(budget.consume(url_text.length()));
    auto match_result = pattern.regex->test(utf16_url, 0);
    if (match_result == regex::MatchResult::LimitExceeded)
        return Error::from_string_literal("URL matcher regular expression execution limit exceeded");
    return match_result == regex::MatchResult::Match;
}

static ErrorOr<bool> any_structural_match(Vector<StructuralPattern> const& patterns, URL::URL const& url, StringView actual_path_query, EvaluationBudget& budget)
{
    for (auto const& pattern : patterns) {
        if (TRY(structural_pattern_matches(pattern, url, actual_path_query, budget)))
            return true;
    }
    return false;
}

static ErrorOr<bool> any_text_match(Vector<TextPattern> const& patterns, StringView url_text, Utf16String const& utf16_url, EvaluationBudget& budget)
{
    for (auto const& pattern : patterns) {
        auto matched = TRY(text_pattern_matches(pattern, url_text, utf16_url, budget));
        if (matched)
            return true;
    }
    return false;
}

URLMatcher::URLMatcher(OwnPtr<Impl> impl)
    : m_impl(move(impl))
{
}

URLMatcher::URLMatcher(URLMatcher&&) = default;
URLMatcher::~URLMatcher() = default;

ErrorOr<URLMatcher, String> URLMatcher::create(URLMatcherPatterns patterns)
{
    size_t pattern_count = patterns.matches.size() + patterns.includes.size() + patterns.excludes.size() + patterns.exclude_matches.size();
    if (pattern_count > MAX_PATTERN_COUNT)
        return validation_error("all"sv, pattern_count, "configuration exceeds 4096 patterns"sv);

    size_t total_bytes = 0;
    auto add_sizes = [&](Vector<String> const& values, StringView category) -> ErrorOr<void, String> {
        for (size_t index = 0; index < values.size(); ++index) {
            auto bytes = values[index].bytes().size();
            if (bytes == 0 || bytes > MAX_PATTERN_BYTES)
                return validation_error(category, index, "pattern is empty or exceeds 8 KiB"sv);
            if (bytes > MAX_TOTAL_PATTERN_BYTES - total_bytes)
                return validation_error(category, index, "configuration exceeds 1 MiB of pattern text"sv);
            total_bytes += bytes;
        }
        return {};
    };
    TRY(add_sizes(patterns.matches, "@match"sv));
    TRY(add_sizes(patterns.includes, "@include"sv));
    TRY(add_sizes(patterns.excludes, "@exclude"sv));
    TRY(add_sizes(patterns.exclude_matches, "@exclude-match"sv));

    auto impl = adopt_own(*new Impl);
    impl->noframes = patterns.noframes;
    impl->has_positive_patterns = !patterns.matches.is_empty() || !patterns.includes.is_empty();

    for (size_t index = 0; index < patterns.matches.size(); ++index)
        impl->matches.append(TRY(parse_structural_pattern(patterns.matches[index].bytes_as_string_view(), "@match"sv, index)));
    for (size_t index = 0; index < patterns.exclude_matches.size(); ++index)
        impl->exclude_matches.append(TRY(parse_structural_pattern(patterns.exclude_matches[index].bytes_as_string_view(), "@exclude-match"sv, index)));
    for (size_t index = 0; index < patterns.includes.size(); ++index)
        impl->includes.append(TRY(compile_text_pattern(patterns.includes[index], "@include"sv, index)));
    for (size_t index = 0; index < patterns.excludes.size(); ++index)
        impl->excludes.append(TRY(compile_text_pattern(patterns.excludes[index], "@exclude"sv, index)));

    return URLMatcher { move(impl) };
}

ErrorOr<bool> URLMatcher::matches(URL::URL const& input_url, URLMatcherFrameContext frame_context) const
{
    if (frame_context.is_subframe && m_impl->noframes)
        return false;

    auto const* url = &input_url;
    if (input_url.scheme() == "about"sv) {
        auto serialized = input_url.serialize(URL::ExcludeFragment::Yes);
        if ((serialized != "about:blank"sv && serialized != "about:srcdoc"sv)
            || !frame_context.allow_inherited_about_match || !frame_context.trusted_initiator_url.has_value())
            return false;
        url = &*frame_context.trusted_initiator_url;
    }
    if (!is_supported_url(*url))
        return false;

    auto url_text = url->serialize(URL::ExcludeFragment::Yes);
    if (url_text.bytes().size() > MAX_URL_BYTES)
        return Error::from_string_literal("URL exceeds the 1 MiB matching limit");

    auto actual_path_query = path_and_query(*url);
    auto utf16_url = Utf16String::from_utf8(url_text.bytes_as_string_view());
    EvaluationBudget budget;
    auto positive_structural = TRY(any_structural_match(m_impl->matches, *url, actual_path_query.bytes_as_string_view(), budget));
    auto positive_text = TRY(any_text_match(m_impl->includes, url_text.bytes_as_string_view(), utf16_url, budget));
    if (m_impl->has_positive_patterns && !positive_structural && !positive_text)
        return false;

    auto negative_structural = TRY(any_structural_match(m_impl->exclude_matches, *url, actual_path_query.bytes_as_string_view(), budget));
    if (negative_structural)
        return false;
    auto negative_text = TRY(any_text_match(m_impl->excludes, url_text.bytes_as_string_view(), utf16_url, budget));
    return !negative_text;
}

}
