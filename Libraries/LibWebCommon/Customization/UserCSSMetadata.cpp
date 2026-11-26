/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/CharacterTypes.h>
#include <AK/StringUtils.h>
#include <LibGfx/Color.h>
#include <LibURL/Parser.h>
#include <LibWebCommon/Customization/UserCSSMetadata.h>

#include <cmath>

namespace Web::Customization {

static constexpr size_t MAX_SOURCE_BYTES = 16 * 1024 * 1024;
static constexpr size_t MAX_METADATA_BYTES = 256 * 1024;
static constexpr size_t MAX_DIRECTIVES = 1024;
static constexpr size_t MAX_VARIABLES = 256;
static constexpr size_t MAX_OPTIONS_PER_VARIABLE = 128;
static constexpr size_t MAX_TEXT_BYTES = 8192;
static constexpr size_t MAX_VALUE_SCAN_BYTES = 32 * 1024;
static constexpr auto OPEN_MARKER = "==UserStyle=="sv;
static constexpr auto CLOSE_MARKER = "==/UserStyle=="sv;

static bool ascii_equal_ignoring_case(StringView a, StringView b)
{
    if (a.length() != b.length())
        return false;
    for (size_t i = 0; i < a.length(); ++i) {
        auto ca = static_cast<u8>(a[i]);
        auto cb = static_cast<u8>(b[i]);
        if (to_ascii_lowercase(ca) != to_ascii_lowercase(cb))
            return false;
    }
    return true;
}

static Optional<size_t> find_ascii_ignoring_case(StringView text, StringView needle, size_t start)
{
    if (needle.is_empty() || needle.length() > text.length())
        return {};
    for (size_t i = start; i + needle.length() <= text.length(); ++i) {
        if (ascii_equal_ignoring_case(text.substring_view(i, needle.length()), needle))
            return i;
    }
    return {};
}

static Optional<size_t> find_css_comment_start(StringView source, size_t start)
{
    if (start == 0 && source.starts_with("\xef\xbb\xbf"sv))
        start = 3;
    bool at_line_start = start == 0 || (start == 3 && source.starts_with("\xef\xbb\xbf"sv));
    Optional<char> quote;
    for (size_t i = start; i + 1 < source.length(); ++i) {
        auto ch = source[i];
        auto was_at_line_start = at_line_start;
        if (ch == '\n')
            at_line_start = true;
        else if (!is_ascii_space(ch))
            at_line_start = false;
        if (quote.has_value()) {
            if (ch == '\\') {
                ++i;
                continue;
            }
            if (ch == *quote)
                quote.clear();
            continue;
        }
        if (ch == '\\') {
            ++i;
            continue;
        }
        if (ch == '"' || ch == '\'') {
            quote = ch;
            continue;
        }
        if (ch == '/' && source[i + 1] == '*')
            return i;
        if (was_at_line_start && ch == '/' && source[i + 1] == '/') {
            auto line_end = source.find('\n', i + 2).value_or(source.length());
            if (ascii_equal_ignoring_case(source.substring_view(i + 2, line_end - i - 2).trim_whitespace(), OPEN_MARKER))
                return i;
        }
    }
    return {};
}

static bool marker_follows_comment_open(StringView source, size_t comment_open, size_t& marker_start)
{
    auto cursor = comment_open + 2;
    if (cursor < source.length() && source[cursor] == '!')
        ++cursor;
    while (cursor < source.length() && (is_ascii_space(source[cursor]) || source[cursor] == '*'))
        ++cursor;
    if (cursor + OPEN_MARKER.length() > source.length() || !ascii_equal_ignoring_case(source.substring_view(cursor, OPEN_MARKER.length()), OPEN_MARKER))
        return false;
    marker_start = cursor;
    return true;
}

static void add_diagnostic(UserCSSMetadataParseResult& result, UserCSSDiagnosticSeverity severity, StringView code, StringView message, size_t line, size_t offset)
{
    result.diagnostics.append({ severity, MUST(String::from_utf8(code)), MUST(String::from_utf8(message)), line, offset });
}

static void add_error(UserCSSMetadataParseResult& result, StringView code, StringView message, size_t line, size_t offset)
{
    add_diagnostic(result, UserCSSDiagnosticSeverity::Error, code, message, line, offset);
}

static void add_range_error(UserCSSMetadataParseResult& result, StringView code, StringView message, size_t line, size_t offset)
{
    add_error(result, code, message, line, offset);
}

static Optional<URL::URL> parse_safe_url(StringView value)
{
    if (value.is_empty())
        return {};
    for (auto byte : value.bytes()) {
        if (byte <= 0x20 || byte == 0x7f)
            return {};
    }
    auto parsed = URL::Parser::basic_parse(value);
    if (!parsed.has_value() || (parsed->scheme() != "http"sv && parsed->scheme() != "https"sv))
        return {};
    if (!parsed->username().is_empty() || !parsed->password().is_empty())
        return {};
    return parsed.release_value();
}

static bool is_version(StringView value)
{
    if (value.starts_with('v'))
        value = value.substring_view(1);
    auto consume_digits = [&](size_t& pos) {
        auto begin = pos;
        while (pos < value.length() && is_ascii_digit(value[pos]))
            ++pos;
        return pos != begin;
    };
    auto consume_ident = [&](size_t& pos) {
        auto begin = pos;
        while (pos < value.length() && (is_ascii_alphanumeric(value[pos]) || value[pos] == '_' || value[pos] == '-'))
            ++pos;
        return pos != begin;
    };

    size_t pos = 0;
    if (!consume_digits(pos))
        return false;
    while (pos < value.length() && value[pos] == '.') {
        ++pos;
        if (!consume_digits(pos))
            return false;
    }
    if (pos < value.length() && value[pos] == '-') {
        ++pos;
        if (!consume_ident(pos))
            return false;
        while (pos < value.length() && value[pos] == '.') {
            ++pos;
            if (!consume_ident(pos))
                return false;
        }
    }
    if (pos < value.length() && value[pos] == '+') {
        ++pos;
        if (!consume_ident(pos))
            return false;
        while (pos < value.length() && value[pos] == '.') {
            ++pos;
            if (!consume_ident(pos))
                return false;
        }
    }
    return pos == value.length();
}

static Optional<String> parse_value_token(StringView input, size_t& position, bool allow_unquoted);

static String parse_metadata_text(StringView value)
{
    size_t position = 0;
    auto unquoted = parse_value_token(value, position, false);
    if (unquoted.has_value() && value.substring_view(position).trim_whitespace().is_empty())
        return unquoted.release_value();
    return MUST(String::from_utf8(value));
}

static size_t line_number_at(StringView source, size_t offset)
{
    size_t line = 1;
    for (size_t i = 0; i < min(offset, source.length()); ++i) {
        if (source[i] == '\n')
            ++line;
    }
    return line;
}

struct CommentBounds {
    size_t comment_start { 0 };
    size_t content_start { 0 };
    size_t end_marker_start { 0 };
    size_t comment_end { 0 };
    bool uses_line_comments { false };
};

static Optional<CommentBounds> find_line_metadata_comment(StringView source, size_t comment_open, UserCSSMetadataParseResult& result)
{
    auto first_line_end = source.find('\n', comment_open).value_or(source.length());
    for (auto start = first_line_end + 1; start < source.length();) {
        auto end = source.find('\n', start).value_or(source.length());
        auto line = source.substring_view(start, end - start).trim_whitespace();
        if (!line.is_empty()) {
            if (!line.starts_with("//"sv))
                break;
            auto text = line.substring_view(2).trim_whitespace();
            if (ascii_equal_ignoring_case(text, OPEN_MARKER)) {
                add_error(result, "duplicate-metadata-block"sv, "Only one UserCSS metadata block is supported"sv, line_number_at(source, start), start);
                return {};
            }
            if (ascii_equal_ignoring_case(text, CLOSE_MARKER))
                return CommentBounds { comment_open, first_line_end, start, end, true };
        }
        start = end + 1;
    }
    add_error(result, "missing-end-marker"sv, "UserCSS metadata is missing ==/UserStyle=="sv, line_number_at(source, comment_open), comment_open);
    return {};
}

static Optional<CommentBounds> find_metadata_comment(StringView source, UserCSSMetadataParseResult& result)
{
    size_t search = 0;
    Optional<CommentBounds> found;
    while (true) {
        auto comment_open = find_css_comment_start(source, search);
        if (!comment_open.has_value())
            break;
        if (source[*comment_open + 1] == '/') {
            if (found.has_value()) {
                add_error(result, "duplicate-metadata-block"sv, "Only one UserCSS metadata block is supported"sv, line_number_at(source, *comment_open), *comment_open);
                return {};
            }
            found = find_line_metadata_comment(source, *comment_open, result);
            if (!found.has_value())
                return {};
            search = found->comment_end;
            continue;
        }
        auto comment_close = source.find("*/"sv, *comment_open + 2);
        if (!comment_close.has_value()) {
            add_error(result, "unterminated-comment"sv, "Unterminated CSS comment"sv, 1, *comment_open);
            return {};
        }
        size_t open_start = 0;
        if (marker_follows_comment_open(source, *comment_open, open_start)) {
            auto close_absolute = find_ascii_ignoring_case(source, CLOSE_MARKER, open_start + OPEN_MARKER.length());
            if (!close_absolute.has_value() || *close_absolute >= *comment_close) {
                add_error(result, "missing-end-marker"sv, "UserCSS metadata is missing ==/UserStyle=="sv, 1, open_start);
                return {};
            }
            if (found.has_value()) {
                add_error(result, "duplicate-metadata-block"sv, "Only one UserCSS metadata block is supported"sv, 1, open_start);
                return {};
            }
            found = CommentBounds {
                .comment_start = *comment_open,
                .content_start = open_start + OPEN_MARKER.length(),
                .end_marker_start = *close_absolute,
                .comment_end = *comment_close + 2,
            };
        }
        search = *comment_close + 2;
    }
    if (!found.has_value())
        add_error(result, "missing-metadata"sv, "Could not find a UserCSS metadata comment"sv, 1, 0);
    return found;
}

bool is_complete_usercss_metadata_comment(StringView source)
{
    if (source.length() > MAX_METADATA_BYTES)
        return false;
    UserCSSMetadataParseResult result;
    auto bounds = find_metadata_comment(source, result);
    return bounds.has_value() && bounds->comment_start == 0 && bounds->comment_end == source.length();
}

static StringView strip_comment_prefix(StringView line, CommentBounds const& bounds)
{
    line = line.trim_whitespace(TrimMode::Left);
    if (bounds.uses_line_comments)
        return line.starts_with("//"sv) ? line.substring_view(2).trim_whitespace(TrimMode::Left) : StringView {};
    if (line.starts_with('*')) {
        line = line.substring_view(1).trim_whitespace(TrimMode::Left);
        if (line.starts_with('/'))
            return {};
    }
    return line;
}

struct DirectiveLine {
    UserCSSDirective directive;
    String value;
};

static Vector<DirectiveLine> extract_directives(StringView source, CommentBounds const& bounds, UserCSSMetadataParseResult& result)
{
    Vector<DirectiveLine> directives;
    size_t position = bounds.content_start;
    size_t line_number = line_number_at(source, bounds.content_start);
    while (position < bounds.end_marker_start) {
        auto line_start = position;
        auto newline = source.find('\n', position);
        auto line_end = min(newline.value_or(bounds.end_marker_start), bounds.end_marker_start);
        auto full_line = source.substring_view(line_start, line_end - line_start);
        auto content = strip_comment_prefix(full_line, bounds);
        if (content.starts_with('@')) {
            auto directive_line = line_number;
            if (directives.size() >= MAX_DIRECTIVES) {
                add_error(result, "too-many-directives"sv, "UserCSS metadata exceeds the directive limit"sv, line_number, line_start);
                return directives;
            }
            size_t key_end = 1;
            while (key_end < content.length() && (is_ascii_alphanumeric(content[key_end]) || content[key_end] == '-' || content[key_end] == '_'))
                ++key_end;
            if (key_end == 1) {
                add_error(result, "invalid-directive-key"sv, "Malformed UserCSS metadata directive"sv, line_number, line_start);
            } else {
                auto key = content.substring_view(1, key_end - 1);
                auto value = content.substring_view(key_end).trim_whitespace();
                auto value_offset = static_cast<size_t>(content.characters_without_null_termination() - full_line.characters_without_null_termination()) + static_cast<size_t>(value.characters_without_null_termination() - content.characters_without_null_termination());
                size_t directive_end = line_end;
                StringBuilder multiline_value;
                if (key == "var"sv && (value.starts_with("select "sv) || value.starts_with("dropdown "sv) || value.starts_with("image "sv) || value.starts_with("number "sv) || value.starts_with("range "sv))) {
                    // JSON arrays/objects may span lines. Accumulate only while delimiters remain open.
                    int square_depth = 0;
                    int brace_depth = 0;
                    bool in_string = false;
                    char quote = 0;
                    bool escaped = false;
                    auto account = [&](StringView part) {
                        for (auto ch : part.bytes()) {
                            if (in_string) {
                                if (escaped)
                                    escaped = false;
                                else if (ch == '\\')
                                    escaped = true;
                                else if (ch == quote)
                                    in_string = false;
                                continue;
                            }
                            if (ch == '"' || ch == '\'' || ch == '`') {
                                in_string = true;
                                quote = static_cast<char>(ch);
                            } else if (ch == '[')
                                ++square_depth;
                            else if (ch == ']')
                                --square_depth;
                            else if (ch == '{')
                                ++brace_depth;
                            else if (ch == '}')
                                --brace_depth;
                        }
                    };
                    auto value_start = line_start + value_offset;
                    multiline_value.append(value);
                    account(value);
                    auto cursor = line_end;
                    while ((square_depth > 0 || brace_depth > 0) && cursor < bounds.end_marker_start && cursor - value_start < MAX_VALUE_SCAN_BYTES) {
                        auto next_newline = source.find('\n', cursor);
                        if (!next_newline.has_value())
                            break;
                        auto next_start = *next_newline + 1;
                        auto next_end = min(source.find('\n', next_start).value_or(bounds.end_marker_start), bounds.end_marker_start);
                        auto next_line = strip_comment_prefix(source.substring_view(next_start, next_end - next_start), bounds);
                        multiline_value.append('\n');
                        multiline_value.append(next_line);
                        account(next_line);
                        directive_end = next_end;
                        cursor = next_end;
                        if (next_end < bounds.end_marker_start)
                            ++line_number;
                    }
                    if (square_depth > 0 || brace_depth > 0 || cursor - value_start >= MAX_VALUE_SCAN_BYTES)
                        add_error(result, "unterminated-value"sv, "Unterminated or oversized UserCSS variable value"sv, line_number, value_start);
                    value = multiline_value.string_view().trim_whitespace();
                    line_end = directive_end;
                }
                auto source_value = MUST(String::from_utf8(value));
                directives.append({
                    .directive = { MUST(String::from_utf8(key)), source_value, directive_line, { line_start, line_end } },
                    .value = move(source_value),
                });
            }
        }
        if (line_end < bounds.end_marker_start && source[line_end] == '\n') {
            position = line_end + 1;
            ++line_number;
        } else {
            position = line_end;
        }
    }
    return directives;
}

static Optional<String> parse_value_token(StringView input, size_t& position, bool allow_unquoted)
{
    while (position < input.length() && is_ascii_space(input[position]))
        ++position;
    if (position >= input.length())
        return {};
    auto quote = input[position];
    if (quote != '"' && quote != '\'' && quote != '`') {
        if (!allow_unquoted)
            return {};
        auto start = position;
        while (position < input.length() && !is_ascii_space(input[position]))
            ++position;
        if (start == position || position - start > MAX_TEXT_BYTES)
            return {};
        return MUST(String::from_utf8(input.substring_view(start, position - start)));
    }
    ++position;
    StringBuilder result;
    auto parse_hex_quad = [&](u32& value) {
        if (position + 4 > input.length())
            return false;
        value = 0;
        for (size_t i = 0; i < 4; ++i) {
            auto digit = input[position++];
            value <<= 4;
            if (digit >= '0' && digit <= '9')
                value |= digit - '0';
            else if (digit >= 'a' && digit <= 'f')
                value |= digit - 'a' + 10;
            else if (digit >= 'A' && digit <= 'F')
                value |= digit - 'A' + 10;
            else
                return false;
        }
        return true;
    };
    while (position < input.length()) {
        auto ch = input[position++];
        if (ch == quote)
            return MUST(result.to_string());
        if (ch == '\\' && position < input.length()) {
            auto escaped = input[position++];
            if (escaped == quote || escaped == '\\' || escaped == '/')
                result.append(escaped);
            else if (escaped == 'b')
                result.append('\b');
            else if (escaped == 'f')
                result.append('\f');
            else if (escaped == 'n')
                result.append('\n');
            else if (escaped == 'r')
                result.append('\r');
            else if (escaped == 't')
                result.append('\t');
            else if (escaped == 'u') {
                u32 code_point;
                if (!parse_hex_quad(code_point))
                    return {};
                if (code_point >= 0xd800 && code_point <= 0xdbff) {
                    if (position + 2 > input.length() || input[position] != '\\' || input[position + 1] != 'u')
                        return {};
                    position += 2;
                    u32 low_surrogate;
                    if (!parse_hex_quad(low_surrogate) || low_surrogate < 0xdc00 || low_surrogate > 0xdfff)
                        return {};
                    code_point = 0x10000 + ((code_point - 0xd800) << 10) + (low_surrogate - 0xdc00);
                } else if (code_point >= 0xdc00 && code_point <= 0xdfff) {
                    return {};
                }
                result.append_code_point(code_point);
            } else {
                // usercss-meta's unquote preserves unknown backslash escapes verbatim.
                result.append('\\');
                result.append(escaped);
            }
        } else {
            result.append(ch);
        }
        if (result.length() > MAX_TEXT_BYTES)
            return {};
    }
    return {};
}

class JsonCursor {
public:
    explicit JsonCursor(StringView input)
        : m_input(input)
    {
    }

    bool parse_select(Vector<UserCSSSelectOption>& options, Optional<String>& selected_default)
    {
        skip_space();
        bool is_array = peek() == '[';
        if (!is_array && peek() != '{')
            return false;
        auto close = is_array ? ']' : '}';
        ++m_position;
        skip_space();
        if (peek() == close) {
            ++m_position;
            return false;
        }
        while (m_position < m_input.length() && options.size() < MAX_OPTIONS_PER_VARIABLE) {
            auto key = parse_string();
            if (!key.has_value())
                return false;
            Optional<String> value;
            if (!is_array) {
                skip_space();
                if (peek() != ':')
                    return false;
                ++m_position;
                skip_space();
                value = parse_string();
                if (!value.has_value())
                    return false;
            }
            auto option = move(key.value());
            bool is_default = option.ends_with('*');
            if (is_default)
                option = MUST(String::from_utf8(option.bytes_as_string_view().substring_view(0, option.bytes_as_string_view().length() - 1)));
            String name = option;
            String label = option;
            auto colon = option.bytes_as_string_view().find(':');
            if (colon.has_value()) {
                auto candidate = option.bytes_as_string_view().substring_view(0, *colon);
                auto remainder = option.bytes_as_string_view().substring_view(*colon + 1);
                bool valid_candidate = !candidate.is_empty();
                for (auto ch : candidate.bytes())
                    valid_candidate &= is_ascii_alphanumeric(ch) || ch == '_';
                if (valid_candidate) {
                    name = MUST(String::from_utf8(candidate));
                    label = MUST(String::from_utf8(remainder));
                }
            }
            if (name.is_empty() || label.is_empty())
                return false;
            if (options.contains([&](auto const& existing) { return existing.name == name; }))
                return false;
            if (is_default) {
                if (selected_default.has_value())
                    return false;
                selected_default = name;
            }
            auto option_value = is_array ? name : value.release_value();
            options.append({ move(name), move(label), move(option_value), is_default, 0 });
            skip_space();
            if (peek() == close) {
                ++m_position;
                return m_position == m_input.length() || m_input.substring_view(m_position).trim_whitespace().is_empty();
            }
            if (peek() != ',')
                return false;
            ++m_position;
            skip_space();
        }
        return false;
    }

    bool parse_range(UserCSSVariable& variable)
    {
        skip_space();
        if (peek() != '[') {
            auto number = parse_number();
            if (!number.has_value())
                return false;
            variable.default_value = MUST(String::from_utf8(m_input.substring_view(m_number_start, m_position - m_number_start).trim_whitespace()));
            return tail_is_space();
        }
        ++m_position;
        Vector<Optional<double>> numeric_values;
        Optional<String> units;
        size_t item_count = 0;
        bool closed = false;
        skip_space();
        if (peek() == ']')
            return false;
        while (m_position < m_input.length() && item_count < 8) {
            skip_space();
            if (peek() == '"' || peek() == '\'' || peek() == '`') {
                auto parsed = parse_string();
                if (!parsed.has_value() || units.has_value())
                    return false;
                units = parsed.release_value();
            } else if (m_input.substring_view(m_position).starts_with("null"sv)) {
                m_position += 4;
                numeric_values.append({});
            } else {
                auto number = parse_number();
                if (!number.has_value())
                    return false;
                numeric_values.append(number.value());
            }
            ++item_count;
            skip_space();
            if (peek() == ']') {
                ++m_position;
                closed = true;
                break;
            }
            if (peek() != ',')
                return false;
            ++m_position;
        }
        if (!closed || !tail_is_space() || numeric_values.is_empty() || numeric_values.size() > 4 || item_count > 5)
            return false;
        if (units.has_value() && !known_unit(units->bytes_as_string_view()))
            return false;
        variable.default_value = MUST(String::from_utf8(m_input.substring_view(m_number_start, m_position - m_number_start).trim_whitespace()));
        if (numeric_values[0].has_value()) {
            // Values are returned as decimal numbers below; the original JSON text stays available in default_value.
            variable.default_value = MUST(String::formatted("{}", *numeric_values[0]));
        } else {
            return false;
        }
        if (numeric_values.size() > 1)
            variable.minimum = numeric_values[1];
        if (numeric_values.size() > 2)
            variable.maximum = numeric_values[2];
        if (numeric_values.size() > 3)
            variable.step = numeric_values[3];
        if (units.has_value())
            variable.unit = units.release_value();
        auto value = numeric_values[0].value();
        if ((variable.minimum.has_value() && value < *variable.minimum) || (variable.maximum.has_value() && value > *variable.maximum))
            return false;
        if (variable.minimum.has_value() && variable.maximum.has_value() && *variable.minimum > *variable.maximum)
            return false;
        if (variable.step.has_value()) {
            if (*variable.step <= 0)
                return false;
            for (auto number : numeric_values) {
                if (number.has_value() && !is_multiple_of(*number, *variable.step))
                    return false;
            }
        }
        return true;
    }

private:
    char peek() const { return m_position < m_input.length() ? m_input[m_position] : '\0'; }

    void skip_space()
    {
        while (m_position < m_input.length() && is_ascii_space(m_input[m_position]))
            ++m_position;
    }

    bool tail_is_space()
    {
        skip_space();
        return m_position == m_input.length();
    }

    Optional<String> parse_string()
    {
        skip_space();
        auto token = parse_value_token(m_input, m_position, false);
        return token;
    }

    Optional<double> parse_number()
    {
        skip_space();
        m_number_start = m_position;
        auto start = m_position;
        if (peek() == '-')
            ++m_position;
        bool has_digit = false;
        while (is_ascii_digit(peek())) {
            ++m_position;
            has_digit = true;
        }
        if (peek() == '.') {
            ++m_position;
            while (is_ascii_digit(peek())) {
                ++m_position;
                has_digit = true;
            }
        }
        if (!has_digit)
            return {};
        if (peek() == 'e' || peek() == 'E') {
            ++m_position;
            if (peek() == '+' || peek() == '-')
                ++m_position;
            auto exponent_start = m_position;
            while (is_ascii_digit(peek()))
                ++m_position;
            if (m_position == exponent_start)
                return {};
        }
        auto parsed = m_input.substring_view(start, m_position - start).to_number<double>();
        if (!parsed.has_value() || !std::isfinite(*parsed))
            return {};
        return parsed;
    }

    static bool known_unit(StringView unit)
    {
        static constexpr StringView units[] = { "em"sv, "ex"sv, "cap"sv, "ch"sv, "ic"sv, "rem"sv, "lh"sv, "rlh"sv, "vw"sv, "vh"sv, "vi"sv, "vb"sv, "vmin"sv, "vmax"sv, "cm"sv, "mm"sv, "Q"sv, "in"sv, "pt"sv, "pc"sv, "px"sv, "deg"sv, "grad"sv, "rad"sv, "turn"sv, "s"sv, "ms"sv, "Hz"sv, "kHz"sv, "dpi"sv, "dpcm"sv, "dppx"sv, "%"sv };
        for (auto candidate : units) {
            if (candidate == unit)
                return true;
        }
        return false;
    }

    static bool is_multiple_of(double value, double step)
    {
        auto quotient = value / step;
        auto rounded = round(quotient);
        return std::fabs(quotient - rounded) < 1e-9;
    }

    StringView m_input;
    size_t m_position { 0 };
    size_t m_number_start { 0 };
};

static Optional<UserCSSVariableType> parse_variable_type(StringView type)
{
    if (type == "text"sv)
        return UserCSSVariableType::Text;
    if (type == "color"sv)
        return UserCSSVariableType::Color;
    if (type == "checkbox"sv)
        return UserCSSVariableType::Checkbox;
    if (type == "select"sv)
        return UserCSSVariableType::Select;
    // Stylus' UserCSS format treats `dropdown` as the same option-backed control as `select`.
    // Keep the parsed representation normalized so validation, storage and the manager control
    // share the existing bounded option path.
    if (type == "dropdown"sv)
        return UserCSSVariableType::Select;
    // Image options use the same bounded option syntax as select, but resolve only to the
    // safe raster PNG component accepted by UserCSSResourcePolicy.
    if (type == "image"sv)
        return UserCSSVariableType::Image;
    if (type == "number"sv)
        return UserCSSVariableType::Number;
    if (type == "range"sv)
        return UserCSSVariableType::Range;
    return {};
}

static bool valid_variable_name(StringView name)
{
    if (name.is_empty() || name.length() > 128)
        return false;
    for (auto ch : name.bytes()) {
        if (!is_ascii_alphanumeric(ch) && ch != '_' && ch != '-')
            return false;
    }
    return true;
}

static Optional<UserCSSVariable> parse_variable(StringView value, UserCSSDirective const& directive, UserCSSMetadataParseResult& result)
{
    size_t position = 0;
    auto type_token = parse_value_token(value, position, true);
    auto name_token = parse_value_token(value, position, true);
    auto label_token = parse_value_token(value, position, true);
    if (!type_token.has_value() || !name_token.has_value() || !label_token.has_value()) {
        add_error(result, "invalid-variable"sv, "@var requires a type, name, label, and default"sv, directive.line, directive.source_range.start);
        return {};
    }
    auto type = parse_variable_type(type_token->bytes_as_string_view());
    auto variable_name = name_token->bytes_as_string_view();
    if (!type.has_value() || !valid_variable_name(variable_name)) {
        add_error(result, "unsupported-variable"sv, "Unsupported UserCSS variable type or name"sv, directive.line, directive.source_range.start);
        return {};
    }
    auto value_rest = value.substring_view(position).trim_whitespace();
    if (value_rest.is_empty() || value_rest.length() > MAX_TEXT_BYTES) {
        add_error(result, "invalid-variable-default"sv, "@var default is missing or too large"sv, directive.line, directive.source_range.start);
        return {};
    }

    UserCSSVariable variable {
        .type = *type,
        .name = move(name_token.value()),
        .label = move(label_token.value()),
        .line = directive.line,
        .source_range = directive.source_range,
    };
    if (variable.label.is_empty()) {
        add_error(result, "invalid-variable-label"sv, "@var label must not be empty"sv, directive.line, directive.source_range.start);
        return {};
    }

    if (*type == UserCSSVariableType::Text || *type == UserCSSVariableType::Color) {
        size_t token_position = 0;
        auto parsed = parse_value_token(value_rest, token_position, true);
        if (parsed.has_value() && value_rest.substring_view(token_position).trim_whitespace().is_empty())
            variable.default_value = parsed.release_value();
        else
            variable.default_value = MUST(String::from_utf8(value_rest));
        if (variable.default_value.is_empty()) {
            add_error(result, "invalid-variable-default"sv, "@var default must not be empty"sv, directive.line, directive.source_range.start);
            return {};
        }
        if (*type == UserCSSVariableType::Color && !Gfx::Color::from_string(variable.default_value.bytes_as_string_view()).has_value()) {
            add_error(result, "invalid-color-default"sv, "Color default is not accepted by the native color parser"sv, directive.line, directive.source_range.start);
            return {};
        }
    } else if (*type == UserCSSVariableType::Checkbox) {
        if (value_rest != "0"sv && value_rest != "1"sv) {
            add_error(result, "invalid-checkbox-default"sv, "Checkbox default must be 0 or 1"sv, directive.line, directive.source_range.start);
            return {};
        }
        variable.default_value = MUST(String::from_utf8(value_rest));
    } else if (*type == UserCSSVariableType::Select || *type == UserCSSVariableType::Image) {
        JsonCursor cursor(value_rest);
        Optional<String> selected_default;
        if (!cursor.parse_select(variable.options, selected_default)) {
            add_error(result, "invalid-select-options"sv, "Select options must be a bounded JSON array or object of strings"sv, directive.line, directive.source_range.start);
            return {};
        }
        for (auto& option : variable.options)
            option.line = directive.line;
        variable.default_value = selected_default.value_or(variable.options[0].name);
    } else {
        JsonCursor cursor(value_rest);
        if (!cursor.parse_range(variable)) {
            add_error(result, "invalid-range-default"sv, "Number/range default must use supported bounded numeric syntax"sv, directive.line, directive.source_range.start);
            return {};
        }
    }
    return variable;
}

static bool assign_single(Optional<String>& field, StringView value, UserCSSMetadataParseResult& result, UserCSSDirective const& directive)
{
    if (field.has_value()) {
        add_error(result, "duplicate-field"sv, "Duplicate UserCSS metadata field"sv, directive.line, directive.source_range.start);
        return false;
    }
    if (value.is_empty() || value.length() > MAX_TEXT_BYTES) {
        add_error(result, "invalid-field"sv, "UserCSS metadata value is empty or too large"sv, directive.line, directive.source_range.start);
        return false;
    }
    field = parse_metadata_text(value);
    return true;
}

static void parse_metadata_directive(UserCSSMetadata& metadata, UserCSSDirective const& directive, UserCSSMetadataParseResult& result)
{
    auto key = directive.key.bytes_as_string_view();
    auto value = directive.value.bytes_as_string_view().trim_whitespace();
    if (key == "var"sv) {
        if (metadata.variables.size() >= MAX_VARIABLES) {
            add_error(result, "too-many-variables"sv, "UserCSS metadata exceeds the variable limit"sv, directive.line, directive.source_range.start);
            return;
        }
        auto variable = parse_variable(value, directive, result);
        if (!variable.has_value())
            return;
        if (metadata.variables.contains([&](auto const& existing) { return existing.name == variable->name; })) {
            add_error(result, "duplicate-variable"sv, "Duplicate UserCSS variable name"sv, directive.line, directive.source_range.start);
            return;
        }
        metadata.variables.append(variable.release_value());
        return;
    }
    if (key == "name"sv || key == "namespace"sv || key == "version"sv || key == "description"sv || key == "author"sv || key == "license"sv) {
        Optional<String>* field = key == "name"sv ? &metadata.name
            : key == "namespace"sv                ? &metadata.name_space
            : key == "version"sv                  ? &metadata.version
            : key == "description"sv              ? &metadata.description
            : key == "author"sv                   ? &metadata.author
                                                  : &metadata.license;
        assign_single(*field, value, result, directive);
        if (key == "version"sv && field->has_value()) {
            auto normalized = field->value().bytes_as_string_view();
            if (!is_version(normalized)) {
                add_error(result, "invalid-version"sv, "@version does not match the supported relaxed semver syntax"sv, directive.line, directive.source_range.start);
            } else if (normalized.starts_with('v')) {
                *field = MUST(String::from_utf8(normalized.substring_view(1)));
            }
        }
        return;
    }
    if (key == "preprocessor"sv) {
        if (metadata.preprocessor_was_specified) {
            add_error(result, "duplicate-field"sv, "Duplicate UserCSS metadata field"sv, directive.line, directive.source_range.start);
            return;
        }
        metadata.preprocessor_was_specified = true;
        if (value == "default"sv)
            metadata.preprocessor = UserCSSPreprocessor::Default;
        else if (value == "uso"sv)
            metadata.preprocessor = UserCSSPreprocessor::Uso;
        else if (value == "stylus"sv)
            metadata.preprocessor = UserCSSPreprocessor::Stylus;
        else if (value == "less"sv)
            metadata.preprocessor = UserCSSPreprocessor::Less;
        else {
            metadata.preprocessor_was_specified = false;
            add_error(result, "unsupported-preprocessor"sv, "Unsupported @preprocessor; accepted values are default, uso, stylus, and less"sv, directive.line, directive.source_range.start);
        }
        return;
    }
    Optional<URL::URL>* url_field = key == "homepageURL"sv ? &metadata.homepage_url
        : key == "updateURL"sv                             ? &metadata.update_url
        : key == "supportURL"sv                            ? &metadata.support_url
                                                           : nullptr;
    if (url_field) {
        if (url_field->has_value()) {
            add_error(result, "duplicate-field"sv, "Duplicate UserCSS metadata field"sv, directive.line, directive.source_range.start);
            return;
        }
        auto url_value = parse_metadata_text(value);
        auto url = parse_safe_url(url_value.bytes_as_string_view());
        if (!url.has_value()) {
            add_error(result, "invalid-url"sv, "UserCSS metadata URLs must be absolute credential-free HTTP(S) URLs"sv, directive.line, directive.source_range.start);
            return;
        }
        *url_field = url.release_value();
        return;
    }
    metadata.unknown_directives.append(directive);
    add_diagnostic(result, UserCSSDiagnosticSeverity::Warning, "unknown-metadata"sv, "Unknown UserCSS metadata key retained as raw input"sv, directive.line, directive.source_range.start);
}

UserCSSMetadataParseResult parse_usercss_metadata(StringView source)
{
    UserCSSMetadataParseResult result;
    if (source.length() > MAX_SOURCE_BYTES) {
        add_error(result, "source-too-large"sv, "UserCSS source exceeds 16 MiB"sv, 1, 0);
        return result;
    }
    if (String::from_utf8(source).is_error()) {
        add_error(result, "invalid-utf8"sv, "UserCSS source must be valid UTF-8"sv, 1, 0);
        return result;
    }
    auto bounds = find_metadata_comment(source, result);
    if (!bounds.has_value())
        return result;
    if (bounds->comment_end - bounds->comment_start > MAX_METADATA_BYTES) {
        add_error(result, "metadata-too-large"sv, "UserCSS metadata comment exceeds 256 KiB"sv, 1, bounds->comment_start);
        return result;
    }

    UserCSSMetadata metadata;
    metadata.metadata_comment_range = { bounds->comment_start, bounds->comment_end };
    auto directives = extract_directives(source, *bounds, result);
    for (auto const& entry : directives) {
        metadata.directives.append(entry.directive);
        parse_metadata_directive(metadata, entry.directive, result);
    }

    auto has_required = [&](Optional<String> const& value) { return value.has_value() && !value->is_empty(); };
    if (!has_required(metadata.name))
        add_range_error(result, "missing-required-field"sv, "Missing required @name"sv, 1, bounds->comment_start);
    if (!has_required(metadata.name_space))
        add_range_error(result, "missing-required-field"sv, "Missing required @namespace"sv, 1, bounds->comment_start);
    if (!has_required(metadata.version))
        add_range_error(result, "missing-required-field"sv, "Missing required @version"sv, 1, bounds->comment_start);

    result.metadata = move(metadata);
    return result;
}

}
