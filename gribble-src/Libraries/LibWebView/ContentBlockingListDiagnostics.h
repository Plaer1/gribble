/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Span.h>
#include <AK/Checked.h>
#include <AK/NumericLimits.h>
#include <AK/StdLibExtras.h>
#include <AK/StringView.h>
#include <AK/Types.h>

namespace WebView {

inline constexpr size_t maximum_combined_content_blocker_list_size = 256 * 1024 * 1024;

// load_content_blocker_lists() accounts for a newline after every source and
// the custom-rules buffer, including when either is empty. Keep import
// admission on the same byte formula so an import cannot be reported as
// successful while the combined snapshot silently remains on its last-good
// buffer.
inline bool combined_content_blocker_list_size_with_import_is_within_limit(ReadonlySpan<size_t> existing_list_sizes, size_t custom_rules_size, size_t imported_list_size)
{
    Checked<size_t> total_size = 0;
    total_size += custom_rules_size;
    total_size += 1;
    total_size += imported_list_size;
    total_size += 1;
    for (auto list_size : existing_list_sizes) {
        total_size += list_size;
        total_size += 1;
    }
    return !total_size.has_overflow() && total_size.value() <= maximum_combined_content_blocker_list_size;
}

struct ContentBlockingListDiagnostics {
    // Counts lines containing recognized cosmetic hide exception tokens. These are supported
    // today; the counts are retained for diagnostics and are not compatibility warnings.
    u32 hide_exception_modifier_lines { 0 };
    // These are token sightings only. They do not establish that a line is a valid filter or that
    // the engine accepted/rejected it.
    u32 unsupported_pattern_lines { 0 };
    u32 unsupported_html_filter_lines { 0 };
    u32 unsupported_xpath_lines { 0 };
    u32 unsupported_slash_procedural_lines { 0 };
    u32 unsupported_trusted_scriptlet_lines { 0 };
    u32 replace_modifier_sighting_lines { 0 };
    // Token sightings for the intentionally narrow remove-node-text implementation.
    u32 remove_node_text_scriptlet_lines { 0 };
    bool analysis_complete { true };
    bool input_within_limit { true };
    bool counts_saturated { false };
};

inline ContentBlockingListDiagnostics analyze_content_blocking_list_options(ReadonlyBytes contents)
{
    constexpr size_t maximum_input_bytes = 64 * 1024 * 1024;
    constexpr size_t maximum_lines = 1'000'000;
    constexpr size_t maximum_line_bytes = 16 * 1024;

    ContentBlockingListDiagnostics diagnostics;
    if (contents.size() > maximum_input_bytes) {
        diagnostics.analysis_complete = false;
        diagnostics.input_within_limit = false;
        return diagnostics;
    }

    auto increment = [&](u32& count) {
        if (count == NumericLimits<u32>::max())
            diagnostics.counts_saturated = true;
        else
            ++count;
    };

    auto list = StringView { reinterpret_cast<char const*>(contents.data()), contents.size() };
    size_t line_number = 0;
    list.for_each_split_view('\n', SplitBehavior::Nothing, [&](StringView line) {
        if (line_number++ >= maximum_lines || line.bytes().size() > maximum_line_bytes) {
            diagnostics.analysis_complete = false;
            return IterationDecision::Break;
        }
        line = line.trim_whitespace();
        if (line.is_empty() || line.starts_with('!') || line.starts_with('['))
            return IterationDecision::Continue;

        bool has_unsupported_pattern = false;
        bool has_remove_node_text_scriptlet = line.contains("+js(remove-node-text"sv) || line.contains("+js(rmnt.js"sv);
        if (has_remove_node_text_scriptlet)
            increment(diagnostics.remove_node_text_scriptlet_lines);
        bool has_html_filter_token = line.contains("##^"sv) || line.contains("#@#^"sv);
        bool has_xpath_token = line.contains(":xpath("sv);
        bool has_trusted_scriptlet_token = line.contains("+js(trusted-"sv);
        bool has_slash_procedural_token = false;

        // Recognize only common operator spellings whose arguments may use the unsupported
        // slash-delimited matcher. This deliberately does not parse nested filter syntax.
        constexpr Array operators {
            ":has-text("sv,
            ":matches-attr("sv,
            ":matches-css("sv,
            ":matches-css-before("sv,
            ":matches-css-after("sv,
            ":matches-property("sv,
            ":matches-path("sv,
        };
        for (auto op : operators) {
            size_t search_from = 0;
            while (search_from < line.length()) {
                auto offset = line.substring_view(search_from).find(op);
                if (!offset.has_value())
                    break;
                auto open = search_from + *offset + op.length();
                auto close = line.substring_view(open).find(')');
                if (!close.has_value())
                    break;
                if (line.substring_view(open, *close).contains('/')) {
                    has_slash_procedural_token = true;
                    break;
                }
                search_from = open + *close + 1;
            }
            if (has_slash_procedural_token)
                break;
        }

        has_unsupported_pattern = has_html_filter_token || has_xpath_token || has_slash_procedural_token || has_trusted_scriptlet_token;
        if (has_unsupported_pattern) {
            increment(diagnostics.unsupported_pattern_lines);
            if (has_html_filter_token)
                increment(diagnostics.unsupported_html_filter_lines);
            if (has_xpath_token)
                increment(diagnostics.unsupported_xpath_lines);
            if (has_slash_procedural_token)
                increment(diagnostics.unsupported_slash_procedural_lines);
            if (has_trusted_scriptlet_token)
                increment(diagnostics.unsupported_trusted_scriptlet_lines);
        }

        Optional<size_t> option_separator;
        auto pattern_start = line.starts_with("@@"sv) ? 2u : 0u;
        // A slash-regex filter can contain `$` anchors before its option list.
        // Find the regex's unescaped closing slash and accept an option delimiter
        // only immediately after it. This also handles escaped slashes in the
        // regex body without mistaking them for its terminator.
        if (pattern_start < line.length() && line[pattern_start] == '/') {
            size_t consecutive_backslashes = 0;
            for (size_t index = pattern_start + 1; index < line.length(); ++index) {
                if (line[index] == '/' && consecutive_backslashes % 2 == 0) {
                    if (index + 1 < line.length() && line[index + 1] == '$')
                        option_separator = index + 1;
                    break;
                }
                if (line[index] == '\\')
                    ++consecutive_backslashes;
                else
                    consecutive_backslashes = 0;
            }
        } else {
            // For ordinary patterns, the first unescaped dollar begins network
            // filter options. Later dollars can be part of option values (for
            // example `$1` in a replacement), so choosing the last dollar would
            // misclassify value text as a new option list.
            size_t consecutive_backslashes = 0;
            for (size_t index = 0; index < line.length(); ++index) {
                if (line[index] == '$' && consecutive_backslashes % 2 == 0) {
                    option_separator = index;
                    break;
                }
                if (line[index] == '\\')
                    ++consecutive_backslashes;
                else
                    consecutive_backslashes = 0;
            }
        }
        if (!option_separator.has_value())
            return IterationDecision::Continue;

        auto rule = line.substring_view(0, *option_separator);
        for (auto separator : { "##"sv, "#@#"sv, "#?#"sv, "#$#"sv, "#@$#"sv, "#@?#"sv }) {
            if (rule.find(separator).has_value())
                return IterationDecision::Continue;
        }

        auto options = line.substring_view(*option_separator + 1);
        bool has_hide_exception_modifier = false;
        bool has_replace_modifier_token = false;

        // Find only a positive option-boundary `replace=` spelling. A leading
        // `~` negates an option and must not be reported as active. Honor escaped
        // commas in option values so a comma inside another value is not treated
        // as a separate option. This remains a token scanner, not a filter parser.
        size_t option_start = 0;
        bool escaped = false;
        auto inspect_option = [&](size_t option_end) {
            auto option = options.substring_view(option_start, option_end - option_start).trim_whitespace();
            if (option.starts_with('~'))
                return;
            auto equals = option.find('=');
            if (equals.has_value() && option.substring_view(0, *equals) == "replace"sv)
                has_replace_modifier_token = true;
        };
        for (size_t index = 0; index <= options.length(); ++index) {
            if (index == options.length() || (options[index] == ',' && !escaped)) {
                inspect_option(index);
                option_start = index + 1;
                escaped = false;
                continue;
            }
            if (options[index] == '\\' && !escaped) {
                escaped = true;
                continue;
            }
            escaped = false;
        }

        options.for_each_split_view(',', SplitBehavior::Nothing, [&](StringView option) {
            while (option.starts_with('~'))
                option = option.substring_view(1);
            if (auto equals = option.find('='); equals.has_value())
                option = option.substring_view(0, *equals);
            if (option == "generichide"sv || option == "ghide"sv
                || option == "elemhide"sv || option == "ehide"sv
                || option == "specifichide"sv || option == "shide"sv)
                has_hide_exception_modifier = true;
            return IterationDecision::Continue;
        });

        if (has_hide_exception_modifier)
            increment(diagnostics.hide_exception_modifier_lines);
        if (has_replace_modifier_token) {
            increment(diagnostics.replace_modifier_sighting_lines);
            if (!has_unsupported_pattern)
                increment(diagnostics.unsupported_pattern_lines);
        }
        return IterationDecision::Continue;
    });
    return diagnostics;
}

}
