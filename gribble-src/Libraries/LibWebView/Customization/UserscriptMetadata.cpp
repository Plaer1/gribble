/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/CharacterTypes.h>
#include <AK/StringUtils.h>
#include <LibURL/Parser.h>
#include <LibWebView/Customization/UserscriptMetadata.h>

namespace WebView::Customization {

static constexpr auto START_MARKER = "==UserScript=="sv;
static constexpr auto END_MARKER = "==/UserScript=="sv;
static constexpr size_t MAX_SOURCE_BYTES = 16 * 1024 * 1024;
static constexpr size_t MAX_METADATA_BLOCK_BYTES = 256 * 1024;
static constexpr size_t MAX_DIRECTIVES = 4096;

static void add_diagnostic(ParseResult& result, DiagnosticSeverity severity, StringView code, StringView message, size_t line)
{
    result.diagnostics.append({ severity, MUST(String::from_utf8(code)), MUST(String::from_utf8(message)), line });
}

static bool has_errors(ParseResult const& result)
{
    return result.diagnostics.contains([](auto const& diagnostic) { return diagnostic.severity == DiagnosticSeverity::Error; });
}

static bool is_valid_locale(StringView locale)
{
    if (locale.is_empty())
        return false;
    bool previous_was_separator = true;
    for (auto character : locale.bytes()) {
        bool is_alphanumeric = is_ascii_alphanumeric(character);
        if (is_alphanumeric) {
            previous_was_separator = false;
            continue;
        }
        if (character != '-' || previous_was_separator)
            return false;
        previous_was_separator = true;
    }
    return !previous_was_separator;
}

static bool is_valid_directive_key(StringView key)
{
    if (key.is_empty() || !is_ascii_alpha(key[0]))
        return false;

    Optional<size_t> locale_separator;
    for (size_t index = 0; index < key.length(); ++index) {
        auto character = key[index];
        if (is_ascii_alphanumeric(character) || character == '_' || character == '-')
            continue;
        if (character == ':' && !locale_separator.has_value()) {
            locale_separator = index;
            continue;
        }
        return false;
    }

    if (!locale_separator.has_value())
        return true;
    auto locale = key.substring_view(*locale_separator + 1);
    return is_valid_locale(locale);
}

static bool is_valid_resource_name(StringView name)
{
    if (name.is_empty())
        return false;
    for (auto character : name.bytes()) {
        if (!is_ascii_alphanumeric(character) && character != '_' && character != '-' && character != '.')
            return false;
    }
    return true;
}

static bool is_valid_connect_pattern(StringView host)
{
    if (host == "*"sv || host == "self"sv || host == "localhost"sv)
        return true;
    if (host.starts_with("*."sv))
        host = host.substring_view(2);
    if (host.is_empty() || host.starts_with('.') || host.ends_with('.'))
        return false;
    bool previous_was_separator = true;
    for (size_t index = 0; index < host.length(); ++index) {
        auto character = host[index];
        if (character == '.') {
            if (previous_was_separator || host[index - 1] == '-')
                return false;
            previous_was_separator = true;
            continue;
        }
        if (!is_ascii_alphanumeric(character) && character != '-')
            return false;
        if (previous_was_separator && character == '-')
            return false;
        previous_was_separator = false;
    }
    return !previous_was_separator && host[host.length() - 1] != '-';
}

static Optional<URL::URL> parse_absolute_url(StringView text, Optional<URL::URL> const& base_url)
{
    auto optional_base = base_url.has_value() ? Optional<URL::URL const&>(*base_url) : Optional<URL::URL const&> {};
    auto parsed_url = URL::Parser::basic_parse(text, optional_base);
    if (!parsed_url.has_value() || (parsed_url->scheme() != "http"sv && parsed_url->scheme() != "https"sv))
        return {};
    return parsed_url;
}

static void add_url_error(ParseResult& result, size_t line, StringView directive_name)
{
    add_diagnostic(result, DiagnosticSeverity::Error, "invalid-url"sv,
        ByteString::formatted("@{} must contain an absolute URL or a URL resolved against an explicit base URL", directive_name), line);
}

static void add_conflict(ParseResult& result, size_t line, StringView directive_name)
{
    add_diagnostic(result, DiagnosticSeverity::Error, "conflicting-directive"sv,
        ByteString::formatted("Conflicting values for @{}", directive_name), line);
}

static void assign_single(ParseResult& result, Optional<String>& target, StringView value, size_t line, StringView directive_name)
{
    if (target.has_value() && *target != value) {
        add_conflict(result, line, directive_name);
        return;
    }
    target = MUST(String::from_utf8(value));
}

static void append_localized(ParseResult& result, Vector<LocalizedText>& target, StringView locale, StringView value, size_t line, StringView directive_name)
{
    if (!is_valid_locale(locale)) {
        add_diagnostic(result, DiagnosticSeverity::Error, "invalid-locale"sv,
            ByteString::formatted("Invalid locale in @{}", directive_name), line);
        return;
    }
    for (auto const& entry : target) {
        if (entry.locale == locale) {
            add_conflict(result, line, directive_name);
            return;
        }
    }
    target.append({ MUST(String::from_utf8(locale)), MUST(String::from_utf8(value)), line });
}

static void parse_directive(ParseResult& result, Metadata& metadata, Directive const& directive, Optional<URL::URL> const& base_url)
{
    auto name = directive.name.bytes_as_string_view();
    auto value = directive.value.bytes_as_string_view();
    auto require_value = [&] {
        if (!value.is_empty())
            return true;
        add_diagnostic(result, DiagnosticSeverity::Error, "missing-value"sv,
            ByteString::formatted("@{} requires a value", name), directive.line);
        return false;
    };

    if (name == "name"sv || name.starts_with("name:"sv)) {
        if (!require_value())
            return;
        if (name == "name"sv)
            assign_single(result, metadata.name, value, directive.line, "name"sv);
        else
            append_localized(result, metadata.localized_names, name.substring_view(5), value, directive.line, "name"sv);
        return;
    }
    if (name == "description"sv || name.starts_with("description:"sv)) {
        if (!require_value())
            return;
        if (name == "description"sv)
            assign_single(result, metadata.description, value, directive.line, "description"sv);
        else
            append_localized(result, metadata.localized_descriptions, name.substring_view(12), value, directive.line, "description"sv);
        return;
    }
    if (name == "namespace"sv || name == "version"sv || name == "license"sv || name == "author"sv) {
        if (!require_value())
            return;
        if (name == "namespace"sv)
            assign_single(result, metadata.name_space, value, directive.line, name);
        else if (name == "version"sv)
            assign_single(result, metadata.version, value, directive.line, name);
        else if (name == "license"sv)
            assign_single(result, metadata.license, value, directive.line, name);
        else
            assign_single(result, metadata.author, value, directive.line, name);
        return;
    }
    if (name == "include"sv || name == "match"sv || name == "exclude"sv || name == "exclude-match"sv) {
        if (!require_value())
            return;
        if (value.contains('\n') || value.contains('\r')) {
            add_diagnostic(result, DiagnosticSeverity::Error, "invalid-pattern"sv, "Match patterns must be one line"sv, directive.line);
            return;
        }
        auto stored = MUST(String::from_utf8(value));
        if (name == "include"sv)
            metadata.includes.append(move(stored));
        else if (name == "match"sv)
            metadata.matches.append(move(stored));
        else if (name == "exclude"sv)
            metadata.excludes.append(move(stored));
        else
            metadata.exclude_matches.append(move(stored));
        return;
    }
    if (name == "run-at"sv) {
        if (!require_value())
            return;
        Optional<RunAt> parsed_run_at;
        if (value == "document-start"sv)
            parsed_run_at = RunAt::DocumentStart;
        else if (value == "document-end"sv)
            parsed_run_at = RunAt::DocumentEnd;
        else if (value == "document-idle"sv)
            parsed_run_at = RunAt::Idle;
        else {
            add_diagnostic(result, DiagnosticSeverity::Error, "invalid-run-at"sv,
                "@run-at must be document-start, document-end, or document-idle"sv, directive.line);
            return;
        }
        if (metadata.run_at_was_specified && metadata.run_at != *parsed_run_at) {
            add_conflict(result, directive.line, "run-at"sv);
            return;
        }
        metadata.run_at = *parsed_run_at;
        metadata.run_at_was_specified = true;
        return;
    }
    if (name == "noframes"sv) {
        if (!value.is_empty()) {
            add_diagnostic(result, DiagnosticSeverity::Error, "unexpected-value"sv, "@noframes does not take a value"sv, directive.line);
            return;
        }
        metadata.noframes = true;
        return;
    }
    if (name == "grant"sv) {
        if (!require_value())
            return;
        if (value == "none"sv) {
            metadata.grants_none = true;
            return;
        }
        if (value.find_any_of(" \t\r\n"sv).has_value()) {
            add_diagnostic(result, DiagnosticSeverity::Error, "invalid-grant"sv, "A @grant value must be one capability name"sv, directive.line);
            return;
        }
        metadata.grants.append(MUST(String::from_utf8(value)));
        return;
    }
    if (name == "connect"sv) {
        if (!require_value())
            return;
        if (!is_valid_connect_pattern(value)) {
            add_diagnostic(result, DiagnosticSeverity::Error, "invalid-connect"sv, "@connect requires a host pattern"sv, directive.line);
            return;
        }
        metadata.connects.append(MUST(String::from_utf8(value)));
        return;
    }
    if (name == "require"sv) {
        if (!require_value())
            return;
        auto url = parse_absolute_url(value, base_url);
        if (!url.has_value()) {
            add_url_error(result, directive.line, name);
            return;
        }
        metadata.require_urls.append(url.release_value());
        return;
    }
    if (name == "resource"sv) {
        if (!require_value())
            return;
        auto separator = value.find_any_of(" \t"sv);
        if (!separator.has_value()) {
            add_diagnostic(result, DiagnosticSeverity::Error, "invalid-resource"sv, "@resource requires a name and URL"sv, directive.line);
            return;
        }
        auto resource_name = value.substring_view(0, *separator);
        auto resource_url_text = value.substring_view(*separator).trim_whitespace();
        if (!is_valid_resource_name(resource_name) || resource_url_text.is_empty()) {
            add_diagnostic(result, DiagnosticSeverity::Error, "invalid-resource"sv, "@resource requires a valid name and URL"sv, directive.line);
            return;
        }
        for (auto const& existing : metadata.resources) {
            if (existing.name == resource_name) {
                add_diagnostic(result, DiagnosticSeverity::Error, "duplicate-resource"sv,
                    ByteString::formatted("Duplicate resource name '{}'", resource_name), directive.line);
                return;
            }
        }
        auto url = parse_absolute_url(resource_url_text, base_url);
        if (!url.has_value()) {
            add_url_error(result, directive.line, name);
            return;
        }
        metadata.resources.append(Resource { MUST(String::from_utf8(resource_name)), url.release_value(), directive.line });
        return;
    }

    auto parse_url_value = [&]() -> Optional<URL::URL> {
        if (!require_value())
            return {};
        auto url = parse_absolute_url(value, base_url);
        if (!url.has_value())
            add_url_error(result, directive.line, name);
        return url;
    };
    auto assign_url = [&](Optional<URL::URL>& destination) {
        auto parsed = parse_url_value();
        if (!parsed.has_value())
            return;
        if (destination.has_value() && *destination != *parsed)
            add_conflict(result, directive.line, name);
        else
            destination = parsed.release_value();
    };
    if (name == "updateURL"sv) {
        assign_url(metadata.update_url);
        return;
    }
    if (name == "downloadURL"sv) {
        assign_url(metadata.download_url);
        return;
    }
    if (name == "icon"sv || name == "iconURL"sv) {
        assign_url(metadata.icon_url);
        return;
    }
    if (name == "homepage"sv || name == "homepageURL"sv) {
        assign_url(metadata.homepage_url);
        return;
    }
    if (name == "supportURL"sv) {
        assign_url(metadata.support_url);
        return;
    }

    add_diagnostic(result, DiagnosticSeverity::Warning, "unknown-directive"sv,
        ByteString::formatted("Unknown metadata directive @{} retained verbatim", name), directive.line);
    metadata.unknown_directives.append(directive);
}

ParseResult parse_userscript_metadata(StringView source, Optional<URL::URL> base_url)
{
    ParseResult result;
    if (source.bytes().size() > MAX_SOURCE_BYTES) {
        add_diagnostic(result, DiagnosticSeverity::Error, "source-too-large"sv, "Userscript source exceeds the 16 MiB parsing limit"sv, 0);
        source = source.substring_view(0, MAX_SOURCE_BYTES);
    }
    Metadata metadata;
    bool found_start = false;
    bool found_end = false;
    bool inside_block = false;
    bool uses_block_comment = false;
    Optional<size_t> block_comment_end;
    bool metadata_limit_hit = false;
    size_t metadata_bytes = 0;
    size_t directive_count = 0;
    size_t line_number = 0;
    size_t position = source.starts_with("\xEF\xBB\xBF"sv) ? 3 : 0;
    size_t comment_start = 0;
    auto comment_body = [](StringView line, bool block_comment) {
        auto trimmed = line.trim_whitespace();
        if (block_comment)
            return trimmed.starts_with('*') ? trimmed.substring_view(1).trim_whitespace() : trimmed;
        return trimmed.starts_with("//"sv) ? trimmed.substring_view(2).trim_whitespace() : StringView {};
    };
    while (position <= source.length()) {
        auto newline = source.find('\n', position);
        auto line_end = newline.value_or(source.length());
        auto line = source.substring_view(position, line_end - position);
        auto next_position = newline.has_value() ? line_end + 1 : source.length() + 1;
        auto bytes_on_line = line_end - position + (newline.has_value() ? 1 : 0);
        ++line_number;
        auto text = comment_body(line, uses_block_comment);
        if (!inside_block) {
            auto trimmed = line.trim_whitespace(TrimMode::Left);
            if (trimmed.starts_with("/*"sv)) {
                auto opener = position + static_cast<size_t>(trimmed.characters_without_null_termination() - line.characters_without_null_termination());
                auto close = source.find("*/"sv, opener + 2);
                auto body = source.substring_view(opener + 2, close.value_or(source.length()) - opener - 2);
                // Ordinary block comments, including documentation comments, cannot hide a second line-comment header.
                size_t marker = 0;
                if (body.starts_with('!'))
                    ++marker;
                while (marker < body.length() && (is_ascii_space(body[marker]) || body[marker] == '*'))
                    ++marker;
                if (body.substring_view(marker).starts_with(START_MARKER)) {
                    auto marker_end = opener + 2 + marker + START_MARKER.length();
                    auto marker_line_end = source.find('\n', marker_end).value_or(source.length());
                    auto tail_end = min(marker_line_end, close.value_or(source.length()));
                    if (source.substring_view(marker_end, tail_end - marker_end).trim_whitespace().is_empty()) {
                        uses_block_comment = true;
                        block_comment_end = close;
                        text = START_MARKER;
                        next_position = marker_line_end + 1;
                        bytes_on_line = next_position - position;
                        for (size_t offset = position; offset < marker_line_end; ++offset) {
                            if (source[offset] == '\n')
                                ++line_number;
                        }
                    }
                }
                if (!uses_block_comment) {
                    if (!close.has_value())
                        break;
                    auto after_comment_line = source.find('\n', *close + 2).value_or(source.length());
                    for (size_t offset = position; offset < after_comment_line; ++offset) {
                        if (source[offset] == '\n')
                            ++line_number;
                    }
                    position = after_comment_line + 1;
                    continue;
                }
            }
            if (text == START_MARKER) {
                if (found_start) {
                    add_diagnostic(result, DiagnosticSeverity::Error, "duplicate-block"sv, "Multiple ==UserScript== blocks are not accepted"sv, line_number);
                    position = next_position;
                    continue;
                }
                found_start = true;
                inside_block = true;
                comment_start = position;
                metadata_bytes = bytes_on_line;
                if (metadata_bytes > MAX_METADATA_BLOCK_BYTES) {
                    add_diagnostic(result, DiagnosticSeverity::Error, "metadata-too-large"sv, "Userscript metadata block exceeds the 256 KiB limit"sv, line_number);
                    metadata_limit_hit = true;
                    break;
                }
            } else if (text == END_MARKER && !found_end) {
                add_diagnostic(result, DiagnosticSeverity::Error, "unexpected-end"sv, "Found ==/UserScript== without an open metadata block"sv, line_number);
            }
            position = next_position;
            continue;
        }

        if (block_comment_end.has_value() && *block_comment_end <= line_end) {
            if (*block_comment_end < position)
                break;
            text = comment_body(source.substring_view(position, *block_comment_end - position), true);
            bytes_on_line = *block_comment_end + 2 - position;
        }
        if (bytes_on_line > MAX_METADATA_BLOCK_BYTES - metadata_bytes) {
            add_diagnostic(result, DiagnosticSeverity::Error, "metadata-too-large"sv, "Userscript metadata block exceeds the 256 KiB limit"sv, line_number);
            metadata_limit_hit = true;
            break;
        }
        metadata_bytes += bytes_on_line;

        if (text == END_MARKER) {
            auto end = line_end;
            if (uses_block_comment) {
                if (!block_comment_end.has_value())
                    break;
                if (*block_comment_end > line_end && !source.substring_view(line_end, *block_comment_end - line_end).trim_whitespace().is_empty()) {
                    add_diagnostic(result, DiagnosticSeverity::Error, "unexpected-end"sv, "Only whitespace may follow ==/UserScript== inside the metadata comment"sv, line_number);
                    break;
                }
                end = *block_comment_end + 2;
                if (end - comment_start > MAX_METADATA_BLOCK_BYTES) {
                    add_diagnostic(result, DiagnosticSeverity::Error, "metadata-too-large"sv, "Userscript metadata block exceeds the 256 KiB limit"sv, line_number);
                    metadata_limit_hit = true;
                    break;
                }
            }
            found_end = true;
            inside_block = false;
            result.metadata_comment_range = Web::Customization::SourceRange { comment_start, end };
            break; // A userscript body may contain marker-like text; only the first block is metadata.
        }
        if (text == START_MARKER || (uses_block_comment && comment_body(line, false) == START_MARKER)) {
            add_diagnostic(result, DiagnosticSeverity::Error, "duplicate-block"sv, "Nested ==UserScript== blocks are not accepted"sv, line_number);
            position = next_position;
            continue;
        }
        if (block_comment_end.has_value() && *block_comment_end <= line_end)
            break;
        if (!text.starts_with('@')) {
            position = next_position;
            continue;
        }
        if (directive_count >= MAX_DIRECTIVES) {
            add_diagnostic(result, DiagnosticSeverity::Error, "too-many-directives"sv, "Userscript metadata exceeds the 4096 directive limit"sv, line_number);
            metadata_limit_hit = true;
            break;
        }
        ++directive_count;
        if (String::from_utf8(text).is_error()) {
            add_diagnostic(result, DiagnosticSeverity::Error, "invalid-utf8"sv, "Metadata directive is not valid UTF-8"sv, line_number);
            position = next_position;
            continue;
        }
        auto directive_body = text.substring_view(1);
        auto separator = directive_body.find_any_of(" \t"sv);
        auto directive_name = separator.has_value() ? directive_body.substring_view(0, *separator) : directive_body;
        auto directive_value = separator.has_value() ? directive_body.substring_view(*separator).trim_whitespace() : StringView {};
        Directive directive {
            .name = MUST(String::from_utf8(directive_name)),
            .value = MUST(String::from_utf8(directive_value)),
            .line = line_number,
        };
        result.raw_directives.append(directive);
        metadata.raw_directives.append(directive);
        if (directive_name.is_empty()) {
            add_diagnostic(result, DiagnosticSeverity::Error, "missing-key"sv, "Metadata directive is missing its key"sv, line_number);
            position = next_position;
            continue;
        }
        if (!is_valid_directive_key(directive_name)) {
            add_diagnostic(result, DiagnosticSeverity::Error, "invalid-key"sv, "Directive keys must start with an ASCII letter and contain only ASCII letters, digits, '-', '_', or a valid localization suffix"sv, line_number);
            position = next_position;
            continue;
        }
        parse_directive(result, metadata, directive, base_url);
        position = next_position;
    }

    if (!found_start)
        add_diagnostic(result, DiagnosticSeverity::Error, "missing-block"sv, "No ==UserScript== metadata block was found"sv, 0);
    else if (!found_end && inside_block && !metadata_limit_hit)
        add_diagnostic(result, DiagnosticSeverity::Error, "unterminated-block"sv, "==UserScript== block has no ==/UserScript== terminator"sv, line_number);

    if (metadata.grants_none && !metadata.grants.is_empty()) {
        size_t conflict_line = 0;
        for (auto const& directive : metadata.raw_directives) {
            if (directive.name != "grant"sv)
                continue;
            if (directive.value == "none"sv || !directive.value.is_empty())
                conflict_line = max(conflict_line, directive.line);
        }
        add_diagnostic(result, DiagnosticSeverity::Error, "grant-none-conflict"sv, "@grant none cannot be combined with privileged @grant values"sv, conflict_line);
    }

    if (!has_errors(result)) {
        result.metadata = move(metadata);
    }
    return result;
}

}
