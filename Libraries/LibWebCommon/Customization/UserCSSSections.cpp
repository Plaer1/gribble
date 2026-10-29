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
#include <LibWebCommon/Customization/UserCSSSections.h>

namespace Web::Customization {

static constexpr size_t MAX_TOTAL_CONDITIONS = UserCSSSectionSet::maximum_total_conditions;
static constexpr size_t MAX_DIAGNOSTICS = 64;
static constexpr size_t MAX_MATCH_URL_BYTES = 1024 * 1024;
static constexpr size_t MAX_REGEX_EVALUATION_BYTES = 4 * 1024 * 1024;

struct ParsedData {
    String source;
    Vector<UserCSSSection> sections;
    Vector<UserCSSSectionDiagnostic> diagnostics;
    Vector<Vector<Optional<regex::ECMAScriptRegex>>> regexes_by_section;
    bool valid { true };
};

struct UserCSSSectionSet::Impl {
    AK_ALLOC_WITH_KMALLOC;

    ParsedData data;
};

static bool is_whitespace(u8 ch)
{
    return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\f';
}

static bool is_hex_digit(u8 ch)
{
    return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F');
}

static u32 hex_digit_value(u8 ch)
{
    if (ch >= '0' && ch <= '9')
        return ch - '0';
    if (ch >= 'a' && ch <= 'f')
        return ch - 'a' + 10;
    return ch - 'A' + 10;
}

static bool ascii_equal_ignoring_case(StringView input, StringView expected)
{
    if (input.length() != expected.length())
        return false;
    for (size_t i = 0; i < input.length(); ++i) {
        auto left = static_cast<u8>(input[i]);
        auto right = static_cast<u8>(expected[i]);
        if (to_ascii_lowercase(left) != to_ascii_lowercase(right))
            return false;
    }
    return true;
}

static bool is_css_identifier_byte(u8 ch)
{
    return is_ascii_alphanumeric(ch) || ch == '-' || ch == '_' || ch >= 0x80 || ch == '\\';
}

static void add_error(ParsedData& data, StringView code, StringView message, size_t line, size_t source_offset)
{
    data.valid = false;
    UserCSSSectionDiagnostic diagnostic {
        .code = MUST(String::from_utf8(code)),
        .message = MUST(String::from_utf8(message)),
        .line = line,
        .source_offset = source_offset,
    };
    if (data.diagnostics.size() < MAX_DIAGNOSTICS) {
        data.diagnostics.append(move(diagnostic));
        return;
    }
    for (auto& existing : data.diagnostics) {
        if (existing.code != "too-many-diagnostics"sv) {
            existing = {
                .code = "too-many-diagnostics"_string,
                .message = "Additional UserCSS section errors were omitted"_string,
                .line = line,
                .source_offset = source_offset,
            };
            return;
        }
    }
}

static size_t line_at(StringView source, size_t offset)
{
    size_t line = 1;
    auto end = min(offset, source.length());
    for (size_t i = 0; i < end; ++i) {
        if (source[i] == '\r') {
            ++line;
            if (i + 1 < end && source[i + 1] == '\n')
                ++i;
        } else if (source[i] == '\n') {
            ++line;
        }
    }
    return line;
}

class Parser {
public:
    Parser(ParsedData& data, Optional<SourceRange> metadata_range)
        : m_data(data)
        , m_source(data.source.bytes_as_string_view())
        , m_metadata_range(metadata_range)
    {
    }

    void parse()
    {
        size_t global_start = 0;
        size_t depth = 0;
        size_t parentheses_depth = 0;

        while (m_position < m_source.length() && m_data.valid) {
            auto ch = static_cast<u8>(m_source[m_position]);
            if (ch == '/' && starts_with(m_position, "/*"sv)) {
                if (!consume_comment())
                    break;
                continue;
            }
            if (ch == '\'' || ch == '"') {
                if (!consume_string())
                    break;
                continue;
            }
            if (ch == '\\') {
                if (!consume_escape(nullptr))
                    break;
                continue;
            }
            if (ch == '@' && parentheses_depth == 0 && is_document_rule(m_position)) {
                auto rule_offset = m_position;
                auto rule_line = m_line;
                if (depth != 0) {
                    fail("nested-document-rule"sv, "Nested @-moz-document rules are unsupported"sv, rule_offset, rule_line);
                    break;
                }
                append_global_range(global_start, rule_offset);
                if (!m_data.valid)
                    break;

                auto conditions = parse_document_prelude();
                if (!conditions.has_value() || !m_data.valid)
                    break;
                auto body = parse_document_body();
                if (!body.has_value() || !m_data.valid)
                    break;
                append_section_ranges(body->start, body->end, move(*conditions), rule_line);
                if (!m_data.valid)
                    break;
                global_start = body->end + 1;
                continue;
            }
            if (ch == '(') {
                if (++parentheses_depth > 64) {
                    fail("nesting-limit"sv, "CSS function nesting exceeds 64 levels"sv, m_position, m_line);
                    break;
                }
            } else if (ch == ')') {
                if (parentheses_depth == 0) {
                    fail("unexpected-close-parenthesis"sv, "Unexpected ')' in UserCSS source"sv, m_position, m_line);
                    break;
                }
                --parentheses_depth;
            } else if (parentheses_depth == 0 && ch == '{') {
                if (++depth > 64) {
                    fail("nesting-limit"sv, "CSS block nesting exceeds 64 levels"sv, m_position, m_line);
                    break;
                }
            } else if (parentheses_depth == 0 && ch == '}') {
                if (depth == 0) {
                    fail("unexpected-close-brace"sv, "Unexpected '}' in UserCSS source"sv, m_position, m_line);
                    break;
                }
                --depth;
            }
            advance();
        }

        if (m_data.valid && parentheses_depth != 0)
            fail("unclosed-css-function"sv, "CSS function is missing a closing ')'"sv, m_source.length(), m_line);
        if (m_data.valid && depth != 0)
            fail("unclosed-css-block"sv, "CSS block is missing a closing '}'"sv, m_source.length(), m_line);
        if (m_data.valid)
            append_global_range(global_start, m_source.length());
    }

private:
    struct BodyRange {
        size_t start { 0 };
        size_t end { 0 };
    };

    void advance()
    {
        if (m_position >= m_source.length())
            return;
        if (m_source[m_position] == '\r') {
            ++m_position;
            if (m_position < m_source.length() && m_source[m_position] == '\n')
                ++m_position;
            ++m_line;
            return;
        }
        if (m_source[m_position] == '\n')
            ++m_line;
        ++m_position;
    }

    bool starts_with(size_t offset, StringView needle) const
    {
        return offset <= m_source.length() && needle.length() <= m_source.length() - offset && m_source.substring_view(offset, needle.length()) == needle;
    }

    bool is_document_rule(size_t offset) const
    {
        constexpr auto keyword = "@-moz-document"sv;
        if (offset + keyword.length() > m_source.length() || !ascii_equal_ignoring_case(m_source.substring_view(offset, keyword.length()), keyword))
            return false;
        auto after = offset + keyword.length();
        return after == m_source.length() || !is_css_identifier_byte(static_cast<u8>(m_source[after]));
    }

    bool consume_comment()
    {
        auto start = m_position;
        advance();
        advance();
        while (m_position < m_source.length()) {
            if (starts_with(m_position, "*/"sv)) {
                advance();
                advance();
                return true;
            }
            advance();
        }
        fail("unterminated-comment"sv, "CSS comment is not closed"sv, start, line_at(m_source, start));
        return false;
    }

    bool consume_escape(StringBuilder* decoded)
    {
        auto escape_start = m_position;
        advance();
        if (m_position >= m_source.length()) {
            fail("trailing-escape"sv, "CSS escape is incomplete"sv, escape_start, line_at(m_source, escape_start));
            return false;
        }

        if (m_source[m_position] == '\n' || m_source[m_position] == '\r' || m_source[m_position] == '\f') {
            advance();
            return true;
        }

        size_t digit_count = 0;
        u32 code_point = 0;
        while (m_position < m_source.length() && digit_count < 6 && is_hex_digit(static_cast<u8>(m_source[m_position]))) {
            code_point = (code_point << 4) | hex_digit_value(static_cast<u8>(m_source[m_position]));
            ++digit_count;
            advance();
        }
        if (digit_count > 0) {
            if (code_point == 0 || code_point > 0x10FFFF || (code_point >= 0xD800 && code_point <= 0xDFFF))
                code_point = 0xFFFD;
            if (decoded)
                decoded->append_code_point(code_point);
            if (m_position < m_source.length() && is_whitespace(static_cast<u8>(m_source[m_position])))
                advance();
            return true;
        }

        auto escaped_start = m_position;
        advance();
        if (decoded)
            decoded->append(m_source.substring_view(escaped_start, m_position - escaped_start));
        return true;
    }

    bool consume_string()
    {
        auto start = m_position;
        auto quote = m_source[m_position];
        advance();
        while (m_position < m_source.length()) {
            auto ch = m_source[m_position];
            if (ch == quote) {
                advance();
                return true;
            }
            if (ch == '\\') {
                if (!consume_escape(nullptr))
                    return false;
                continue;
            }
            if (ch == '\n' || ch == '\r' || ch == '\f') {
                fail("newline-in-string"sv, "CSS string contains an unescaped newline"sv, start, line_at(m_source, start));
                return false;
            }
            advance();
        }
        fail("unterminated-string"sv, "CSS string is not closed"sv, start, line_at(m_source, start));
        return false;
    }

    bool skip_space_and_comments()
    {
        while (m_position < m_source.length()) {
            if (is_whitespace(static_cast<u8>(m_source[m_position]))) {
                advance();
                continue;
            }
            if (starts_with(m_position, "/*"sv)) {
                if (!consume_comment())
                    return false;
                continue;
            }
            break;
        }
        return m_data.valid;
    }

    void fail(StringView code, StringView message, size_t offset, size_t line)
    {
        add_error(m_data, code, message, line, offset);
    }

    void append_global_range(size_t start, size_t end)
    {
        if (start >= end)
            return;
        if (!m_metadata_range.has_value() || end <= m_metadata_range->start || start >= m_metadata_range->end) {
            append_section_ranges(start, end, {}, line_at(m_source, start));
            return;
        }
        if (start < m_metadata_range->start)
            append_section_ranges(start, min(end, m_metadata_range->start), {}, line_at(m_source, start));
        if (end > m_metadata_range->end)
            append_section_ranges(max(start, m_metadata_range->end), end, {}, line_at(m_source, max(start, m_metadata_range->end)));
    }

    void append_section_ranges(size_t start, size_t end, Vector<UserCSSSectionCondition> conditions, size_t line)
    {
        auto append_one = [&](size_t section_start, size_t section_end) {
            if (section_start >= section_end)
                return;
            bool only_whitespace = true;
            for (size_t i = section_start; i < section_end; ++i) {
                if (!is_whitespace(static_cast<u8>(m_source[i]))) {
                    only_whitespace = false;
                    break;
                }
            }
            if (only_whitespace)
                return;
            if (m_data.sections.size() >= UserCSSSectionSet::maximum_sections) {
                fail("too-many-sections"sv, "UserCSS source exceeds 4096 sections"sv, section_start, line);
                return;
            }
            if (conditions.size() > MAX_TOTAL_CONDITIONS - min(m_total_conditions, MAX_TOTAL_CONDITIONS)) {
                fail("too-many-conditions"sv, "UserCSS source exceeds the aggregate condition limit"sv, section_start, line);
                return;
            }
            m_total_conditions += conditions.size();
            m_data.sections.append({ { section_start, section_end }, conditions, line });
        };

        if (!m_metadata_range.has_value() || end <= m_metadata_range->start || start >= m_metadata_range->end) {
            append_one(start, end);
            return;
        }
        if (start < m_metadata_range->start)
            append_one(start, min(end, m_metadata_range->start));
        if (end > m_metadata_range->end)
            append_one(max(start, m_metadata_range->end), end);
    }

    Optional<Vector<UserCSSSectionCondition>> parse_document_prelude()
    {
        auto rule_offset = m_position;
        auto rule_line = m_line;
        m_position += "@-moz-document"sv.length();
        if (!skip_space_and_comments())
            return {};

        Vector<UserCSSSectionCondition> conditions;
        while (m_position < m_source.length()) {
            if (conditions.size() >= UserCSSSectionSet::maximum_conditions_per_section) {
                fail("too-many-conditions"sv, "One @-moz-document block exceeds 256 conditions"sv, m_position, m_line);
                return {};
            }
            auto condition_start = m_position;
            auto condition_line = m_line;
            auto name_start = m_position;
            while (m_position < m_source.length()) {
                auto ch = static_cast<u8>(m_source[m_position]);
                if (!is_ascii_alphanumeric(ch) && ch != '-')
                    break;
                advance();
            }
            if (m_position == name_start) {
                fail("invalid-document-condition"sv, "Expected url(), url-prefix(), domain(), or regexp()"sv, m_position, m_line);
                return {};
            }
            auto function_name = m_source.substring_view(name_start, m_position - name_start);
            Optional<UserCSSSectionConditionKind> kind;
            if (ascii_equal_ignoring_case(function_name, "url"sv))
                kind = UserCSSSectionConditionKind::Url;
            else if (ascii_equal_ignoring_case(function_name, "url-prefix"sv))
                kind = UserCSSSectionConditionKind::UrlPrefix;
            else if (ascii_equal_ignoring_case(function_name, "domain"sv))
                kind = UserCSSSectionConditionKind::Domain;
            else if (ascii_equal_ignoring_case(function_name, "regexp"sv))
                kind = UserCSSSectionConditionKind::Regexp;
            else {
                fail("unsupported-document-condition"sv, "Unsupported @-moz-document condition function"sv, name_start, condition_line);
                return {};
            }
            if (!skip_space_and_comments() || m_position >= m_source.length() || m_source[m_position] != '(') {
                fail("invalid-document-condition"sv, "Document condition must have parentheses"sv, m_position, m_line);
                return {};
            }
            advance();

            String value;
            if (!parse_condition_argument(value))
                return {};
            if (value.is_empty()) {
                fail("empty-document-condition"sv, "Document condition value cannot be empty"sv, condition_start, condition_line);
                return {};
            }
            if (kind == UserCSSSectionConditionKind::Regexp && value.bytes().size() > UserCSSSectionSet::maximum_regex_bytes) {
                fail("regex-too-large"sv, "@-moz-document regexp() exceeds 2 KiB"sv, condition_start, condition_line);
                return {};
            }

            UserCSSSectionCondition condition {
                .kind = *kind,
                .value = move(value),
                .source_range = { condition_start, m_position },
                .line = condition_line,
            };
            if (kind == UserCSSSectionConditionKind::Domain) {
                auto host = URL::Parser::parse_host(condition.value.bytes_as_string_view());
                if (!host.has_value() || host->is_empty_host()) {
                    fail("invalid-domain-condition"sv, "domain() requires a valid domain or IP host"sv, condition_start, condition_line);
                    return {};
                }
                condition.domain_matches_subdomains = host->is_domain();
                condition.value = host->serialize();
            }
            conditions.append(move(condition));

            if (!skip_space_and_comments())
                return {};
            if (m_position < m_source.length() && m_source[m_position] == ',') {
                advance();
                if (!skip_space_and_comments())
                    return {};
                continue;
            }
            if (m_position < m_source.length() && m_source[m_position] == '{')
                return conditions;
            fail("missing-document-block"sv, "@-moz-document conditions must be followed by a block"sv, m_position, m_line);
            return {};
        }
        fail("missing-document-block"sv, "@-moz-document block is incomplete"sv, rule_offset, rule_line);
        return {};
    }

    bool parse_condition_argument(String& output)
    {
        if (!skip_space_and_comments())
            return false;
        if (m_position >= m_source.length()) {
            fail("missing-condition-value"sv, "Document condition value is missing"sv, m_position, m_line);
            return false;
        }

        StringBuilder decoded;
        auto quote = m_source[m_position];
        if (quote == '\'' || quote == '"') {
            auto string_start = m_position;
            advance();
            bool closed = false;
            while (m_position < m_source.length()) {
                auto ch = m_source[m_position];
                if (ch == quote) {
                    advance();
                    closed = true;
                    break;
                }
                if (ch == '\\') {
                    if (!consume_escape(&decoded))
                        return false;
                    continue;
                }
                if (ch == '\n' || ch == '\r' || ch == '\f') {
                    fail("newline-in-condition"sv, "Quoted document conditions cannot contain an unescaped newline"sv, string_start, line_at(m_source, string_start));
                    return false;
                }
                auto start = m_position;
                advance();
                decoded.append(m_source.substring_view(start, m_position - start));
            }
            if (!closed) {
                fail("unterminated-condition-string"sv, "Quoted document condition is not closed"sv, string_start, line_at(m_source, string_start));
                return false;
            }
            if (!skip_space_and_comments())
                return false;
            if (m_position >= m_source.length() || m_source[m_position] != ')') {
                fail("invalid-condition-tail"sv, "Unexpected text after quoted document condition"sv, m_position, m_line);
                return false;
            }
            advance();
        } else {
            size_t nested_parentheses = 0;
            bool closed = false;
            while (m_position < m_source.length()) {
                if (starts_with(m_position, "/*"sv)) {
                    if (!consume_comment())
                        return false;
                    decoded.append(' ');
                    continue;
                }
                auto ch = m_source[m_position];
                if (ch == '\\') {
                    if (!consume_escape(&decoded))
                        return false;
                    continue;
                }
                if (ch == '\'' || ch == '"') {
                    fail("unexpected-condition-quote"sv, "Quoted text must be the complete function argument"sv, m_position, m_line);
                    return false;
                }
                if (ch == '(') {
                    ++nested_parentheses;
                    if (nested_parentheses > 64) {
                        fail("nesting-limit"sv, "Document condition nesting exceeds 64 levels"sv, m_position, m_line);
                        return false;
                    }
                    auto start = m_position;
                    advance();
                    decoded.append(m_source.substring_view(start, m_position - start));
                    continue;
                }
                if (ch == ')') {
                    if (nested_parentheses == 0) {
                        advance();
                        closed = true;
                        break;
                    }
                    --nested_parentheses;
                    auto start = m_position;
                    advance();
                    decoded.append(m_source.substring_view(start, m_position - start));
                    continue;
                }
                auto start = m_position;
                advance();
                decoded.append(m_source.substring_view(start, m_position - start));
            }
            if (nested_parentheses != 0 || !closed) {
                fail("unterminated-condition"sv, "Document condition function is not closed"sv, m_position, m_line);
                return false;
            }
        }

        auto value = decoded.string_view().trim_whitespace();
        auto converted = String::from_utf8(value);
        if (converted.is_error()) {
            fail("invalid-condition-utf8"sv, "Document condition is not valid UTF-8"sv, m_position, m_line);
            return false;
        }
        output = converted.release_value();
        return true;
    }

    Optional<BodyRange> parse_document_body()
    {
        if (m_position >= m_source.length() || m_source[m_position] != '{') {
            fail("missing-document-block"sv, "@-moz-document is missing its opening brace"sv, m_position, m_line);
            return {};
        }
        advance();
        auto start = m_position;
        size_t depth = 1;
        size_t parentheses_depth = 0;
        while (m_position < m_source.length()) {
            auto ch = static_cast<u8>(m_source[m_position]);
            if (ch == '/' && starts_with(m_position, "/*"sv)) {
                if (!consume_comment())
                    return {};
                continue;
            }
            if (ch == '\'' || ch == '"') {
                if (!consume_string())
                    return {};
                continue;
            }
            if (ch == '\\') {
                if (!consume_escape(nullptr))
                    return {};
                continue;
            }
            if (ch == '@' && parentheses_depth == 0 && is_document_rule(m_position)) {
                fail("nested-document-rule"sv, "Nested @-moz-document rules are unsupported"sv, m_position, m_line);
                return {};
            }
            if (ch == '(') {
                if (++parentheses_depth > 64) {
                    fail("nesting-limit"sv, "CSS function nesting exceeds 64 levels"sv, m_position, m_line);
                    return {};
                }
            } else if (ch == ')') {
                if (parentheses_depth == 0) {
                    fail("unexpected-close-parenthesis"sv, "Unexpected ')' in @-moz-document body"sv, m_position, m_line);
                    return {};
                }
                --parentheses_depth;
            } else if (parentheses_depth == 0 && ch == '{') {
                if (++depth > 64) {
                    fail("nesting-limit"sv, "CSS block nesting exceeds 64 levels"sv, m_position, m_line);
                    return {};
                }
            } else if (parentheses_depth == 0 && ch == '}') {
                if (--depth == 0) {
                    auto end = m_position;
                    advance();
                    return BodyRange { start, end };
                }
            }
            advance();
        }
        if (parentheses_depth != 0)
            fail("unclosed-css-function"sv, "CSS function is missing a closing ')'"sv, start, line_at(m_source, start));
        else
            fail("unclosed-document-block"sv, "@-moz-document block is missing a closing brace"sv, start, line_at(m_source, start));
        return {};
    }

    ParsedData& m_data;
    StringView m_source;
    Optional<SourceRange> m_metadata_range;
    size_t m_position { 0 };
    size_t m_line { 1 };
    size_t m_total_conditions { 0 };
};

static bool is_utf8_boundary(ReadonlyBytes source, size_t offset)
{
    if (offset == 0 || offset == source.size())
        return true;
    return (source[offset] & 0xC0) != 0x80;
}

static bool is_valid_metadata_range(StringView source, ReadonlyBytes source_bytes, SourceRange range)
{
    if (range.start > range.end || range.end > source_bytes.size() || range.end - range.start < 4)
        return false;
    if (!is_utf8_boundary(source_bytes, range.start) || !is_utf8_boundary(source_bytes, range.end))
        return false;
    auto range_view = source.substring_view(range.start, range.end - range.start);
    if (!range_view.starts_with("/*"sv) || !range_view.ends_with("*/"sv))
        return false;
    auto closing_comment = range_view.find("*/"sv, 2);
    if (!closing_comment.has_value() || *closing_comment != range_view.length() - 2)
        return false;
    size_t marker_start = 2;
    if (marker_start < range_view.length() && range_view[marker_start] == '!')
        ++marker_start;
    while (marker_start < range_view.length() && is_whitespace(static_cast<u8>(range_view[marker_start])))
        ++marker_start;
    constexpr auto open_marker = "==UserStyle=="sv;
    if (marker_start + open_marker.length() > range_view.length() || !ascii_equal_ignoring_case(range_view.substring_view(marker_start, open_marker.length()), open_marker))
        return false;
    auto end_marker = range_view.find("==/UserStyle=="sv, marker_start + open_marker.length());
    return end_marker.has_value() && *end_marker < *closing_comment;
}

static bool compile_section_regexes(ParsedData& data)
{
    data.regexes_by_section.clear();
    for (size_t section_index = 0; section_index < data.sections.size(); ++section_index) {
        auto const& section = data.sections[section_index];
        Vector<Optional<regex::ECMAScriptRegex>> compiled_conditions;
        for (size_t condition_index = 0; condition_index < section.conditions.size(); ++condition_index) {
            auto const& condition = section.conditions[condition_index];
            if (condition.kind != UserCSSSectionConditionKind::Regexp) {
                compiled_conditions.append({});
                continue;
            }
            auto expression = MUST(String::formatted("^({})$", condition.value));
            auto utf16_expression = Utf16String::from_utf8(expression.bytes_as_string_view());
            auto compiled = regex::ECMAScriptRegex::compile(utf16_expression, {});
            if (compiled.is_error()) {
                add_error(data, "invalid-document-regex"sv, "regexp() is not a valid ECMAScript regular expression"sv, condition.line, condition.source_range.start);
                return false;
            }
            compiled_conditions.append(compiled.release_value());
        }
        data.regexes_by_section.append(move(compiled_conditions));
    }
    return true;
}

UserCSSSectionSet::UserCSSSectionSet(OwnPtr<Impl> impl)
    : m_impl(move(impl))
{
}

UserCSSSectionSet::UserCSSSectionSet(UserCSSSectionSet&&) = default;
UserCSSSectionSet::~UserCSSSectionSet() = default;

ErrorOr<UserCSSSectionSet> UserCSSSectionSet::parse(String source, Optional<SourceRange> metadata_range)
{
    auto impl = adopt_own(*new Impl);
    if (source.bytes().size() > maximum_source_bytes) {
        add_error(impl->data, "source-too-large"sv, "UserCSS source exceeds 2 MiB"sv, 1, 0);
        return UserCSSSectionSet(move(impl));
    }
    impl->data.source = move(source);
    auto source_view = impl->data.source.bytes_as_string_view();
    auto source_bytes = impl->data.source.bytes();
    if (metadata_range.has_value() && !is_valid_metadata_range(source_view, source_bytes, *metadata_range)) {
        add_error(impl->data, "invalid-metadata-range"sv, "Metadata range must identify one complete UserStyle CSS comment"sv, line_at(source_view, min(metadata_range->start, source_view.length())), metadata_range->start);
        return UserCSSSectionSet(move(impl));
    }

    Parser parser(impl->data, metadata_range);
    parser.parse();
    if (impl->data.valid && !compile_section_regexes(impl->data))
        impl->data.valid = false;
    if (!impl->data.valid) {
        impl->data.sections.clear();
        impl->data.regexes_by_section.clear();
    }
    return UserCSSSectionSet(move(impl));
}

String const& UserCSSSectionSet::source() const
{
    return m_impl->data.source;
}

ReadonlySpan<UserCSSSection const> UserCSSSectionSet::sections() const
{
    return m_impl->data.sections;
}

ReadonlySpan<UserCSSSectionDiagnostic const> UserCSSSectionSet::diagnostics() const
{
    return m_impl->data.diagnostics;
}

bool UserCSSSectionSet::is_valid() const
{
    return m_impl->data.valid;
}

ErrorOr<bool> UserCSSSectionSet::matches_section(size_t section_index, URL::URL const& url) const
{
    if (!m_impl->data.valid || section_index >= m_impl->data.sections.size())
        return Error::from_string_literal("UserCSS section index is invalid");
    auto const& section = m_impl->data.sections[section_index];
    if (section.conditions.is_empty())
        return true;

    auto const& serialized_url = url.serialize();
    if (serialized_url.bytes().size() > MAX_MATCH_URL_BYTES)
        return Error::from_string_literal("UserCSS matching URL exceeds 1 MiB");
    auto url_without_fragment = url.serialize(URL::ExcludeFragment::Yes);
    Optional<Utf16String> utf16_url;
    size_t remaining_regex_budget = MAX_REGEX_EVALUATION_BYTES;

    for (size_t condition_index = 0; condition_index < section.conditions.size(); ++condition_index) {
        auto const& condition = section.conditions[condition_index];
        auto value = condition.value.bytes_as_string_view();
        switch (condition.kind) {
        case UserCSSSectionConditionKind::Url:
            if (serialized_url == condition.value || url_without_fragment == condition.value)
                return true;
            break;
        case UserCSSSectionConditionKind::UrlPrefix:
            if (serialized_url.bytes_as_string_view().starts_with(value))
                return true;
            break;
        case UserCSSSectionConditionKind::Domain: {
            auto actual_host = url.host();
            if (!actual_host.has_value())
                break;
            auto actual_host_string = actual_host->serialize();
            auto actual = actual_host_string.bytes_as_string_view();
            if (actual == value)
                return true;
            if (condition.domain_matches_subdomains && actual_host->is_domain() && actual.length() > value.length()
                && actual.ends_with(value) && actual[actual.length() - value.length() - 1] == '.')
                return true;
            break;
        }
        case UserCSSSectionConditionKind::Regexp: {
            if (serialized_url.bytes().size() > remaining_regex_budget)
                return Error::from_string_literal("UserCSS section regex evaluation budget exceeded");
            remaining_regex_budget -= serialized_url.bytes().size();
            if (!utf16_url.has_value())
                utf16_url = Utf16String::from_utf8(serialized_url.bytes_as_string_view());
            auto result = m_impl->data.regexes_by_section[section_index][condition_index].value().test(*utf16_url, 0);
            if (result == regex::MatchResult::LimitExceeded)
                return Error::from_string_literal("UserCSS section regular expression execution limit exceeded");
            if (result == regex::MatchResult::Match)
                return true;
            break;
        }
        }
    }
    return false;
}

}
