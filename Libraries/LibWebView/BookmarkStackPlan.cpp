/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibURL/Parser.h>
#include <LibWebView/BookmarkStackPlan.h>

namespace WebView {

static constexpr size_t maximum_source_nodes = 100'000;
static constexpr size_t maximum_depth = 64;
static constexpr size_t maximum_text_bytes = 16 * 1024 * 1024;
static constexpr size_t maximum_diagnostics = 64;
static constexpr size_t maximum_diagnostic_text_bytes = 4096;
static constexpr auto invalid_url_diagnostic = "Skipped bookmark with invalid or unsupported URL"sv;

struct PendingBookmark {
    BookmarkItem const* item { nullptr };
    size_t parent_index { 0 };
    size_t depth { 0 };
};

static Error plan_limit_error()
{
    return Error::from_string_literal("Bookmark folder exceeds import limits");
}

static Error plan_cancelled_error()
{
    return Error::from_string_literal("Bookmark folder import was cancelled");
}

static ErrorOr<void> add_text_size(size_t& total, StringView value)
{
    if (total > maximum_text_bytes || value.length() > maximum_text_bytes - total)
        return plan_limit_error();
    total += value.length();
    return {};
}

static bool replay_url_is_allowed(URL::URL const& url)
{
    auto const& serialized = url.serialize();
    if (serialized.is_empty() || !URL::Parser::basic_parse(serialized.bytes_as_string_view()).has_value())
        return false;
    auto scheme = url.scheme();
    return scheme == "http"sv || scheme == "https"sv || scheme == "file"sv || serialized == "about:blank"sv;
}

ErrorOr<BookmarkStackPlan::Plan> BookmarkStackPlan::build(BookmarkItem::Folder const& selected_folder, OpenMode mode, Function<bool()> should_cancel)
{
    if (should_cancel && should_cancel())
        return plan_cancelled_error();

    Plan result;
    size_t source_node_count = 1;
    size_t total_text_bytes = 0;
    size_t diagnostic_text_bytes = 0;
    auto invalid_url_diagnostic_string = TRY(String::from_utf8(invalid_url_diagnostic));

    auto root_title = selected_folder.title.value_or(String {});
    TRY(add_text_size(total_text_bytes, root_title.bytes_as_string_view()));
    result.nodes.append({
        .kind = Node::Kind::Folder,
        .parent_index = {},
        .title = move(root_title),
        .url = {},
    });

    Vector<PendingBookmark> pending;
    for (size_t i = selected_folder.children.size(); i > 0; --i) {
        if (source_node_count + pending.size() >= maximum_source_nodes)
            return plan_limit_error();
        if (should_cancel && should_cancel())
            return plan_cancelled_error();
        pending.append({ &selected_folder.children[i - 1], 0, 1 });
    }

    while (!pending.is_empty()) {
        if (should_cancel && should_cancel())
            return plan_cancelled_error();
        if (source_node_count >= maximum_source_nodes)
            return plan_limit_error();
        ++source_node_count;

        auto current = pending.take_last();
        if (current.depth > maximum_depth)
            return plan_limit_error();

        if (current.item->is_folder()) {
            auto title = current.item->folder().title.value_or(String {});
            TRY(add_text_size(total_text_bytes, title.bytes_as_string_view()));
            auto folder_index = result.nodes.size();
            result.nodes.append({
                .kind = Node::Kind::Folder,
                .parent_index = current.parent_index,
                .title = move(title),
                .url = {},
            });
            auto const& children = current.item->folder().children;
            for (size_t i = children.size(); i > 0; --i) {
                if (source_node_count + pending.size() >= maximum_source_nodes)
                    return plan_limit_error();
                if (should_cancel && should_cancel())
                    return plan_cancelled_error();
                pending.append({ &children[i - 1], folder_index, current.depth + 1 });
            }
            continue;
        }

        auto const& bookmark = current.item->bookmark();
        auto title = bookmark.title.value_or(String {});
        auto const& url = bookmark.url;
        auto serialized = url.serialize();
        TRY(add_text_size(total_text_bytes, title.bytes_as_string_view()));
        TRY(add_text_size(total_text_bytes, serialized.bytes_as_string_view()));

        if (!replay_url_is_allowed(url)) {
            ++result.skipped_invalid_urls;
            if (result.diagnostics.size() < maximum_diagnostics && invalid_url_diagnostic.length() <= maximum_diagnostic_text_bytes - diagnostic_text_bytes) {
                result.diagnostics.append(invalid_url_diagnostic_string);
                diagnostic_text_bytes += invalid_url_diagnostic.length();
            }
            continue;
        }

        auto leaf_index = result.nodes.size();
        result.nodes.append({
            .kind = Node::Kind::Bookmark,
            .parent_index = current.parent_index,
            .title = move(title),
            .url = url,
        });
        if (mode == OpenMode::Foreground && !result.activation_candidate.has_value())
            result.activation_candidate = leaf_index;
    }

    return result;
}

}
