/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Random.h>
#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <LibWebView/BookmarkStackPlan.h>

using namespace WebView;

static URL::URL planner_url(StringView input)
{
    auto parsed = URL::Parser::basic_parse(input);
    VERIFY(parsed.has_value());
    return parsed.release_value();
}

static BookmarkItem make_bookmark(StringView id, StringView title, StringView url)
{
    return {
        .id = MUST(String::from_utf8(id)),
        .date_added = {},
        .last_modified = {},
        .data = BookmarkItem::Bookmark {
            .url = planner_url(url),
            .title = MUST(String::from_utf8(title)),
            .favicon_hash = {},
        },
    };
}

static BookmarkItem make_invalid_bookmark(StringView id, StringView title, URL::URL url)
{
    return {
        .id = MUST(String::from_utf8(id)),
        .date_added = {},
        .last_modified = {},
        .data = BookmarkItem::Bookmark {
            .url = move(url),
            .title = MUST(String::from_utf8(title)),
            .favicon_hash = {},
        },
    };
}

static BookmarkItem make_folder(StringView id, StringView title, Vector<BookmarkItem> children)
{
    return {
        .id = MUST(String::from_utf8(id)),
        .date_added = {},
        .last_modified = {},
        .data = BookmarkItem::Folder {
            .title = MUST(String::from_utf8(title)),
            .children = move(children),
        },
    };
}

TEST_CASE(nested_order_duplicates_and_empty_folders_are_preserved)
{
    BookmarkItem::Folder root {
        .title = "Root"_string,
        .children = {
            make_bookmark("first"sv, "First"sv, "https://same.example/"sv),
            make_folder("empty"sv, "Empty"sv, {}),
            make_folder("nested"sv, "Nested"sv, {
                                                    make_bookmark("second"sv, "Second"sv, "https://same.example/"sv),
                                                    make_bookmark("third"sv, "Third"sv, "file:///tmp/bookmark.html"sv),
                                                }),
        },
    };

    auto plan = MUST(BookmarkStackPlan::build(root, BookmarkStackPlan::OpenMode::Foreground));
    EXPECT_EQ(plan.nodes.size(), 6uz);
    EXPECT_EQ(plan.nodes[0].kind, BookmarkStackPlan::Node::Kind::Folder);
    EXPECT_EQ(plan.nodes[0].title, "Root"_string);
    EXPECT_EQ(plan.nodes[1].title, "First"_string);
    EXPECT_EQ(plan.nodes[2].kind, BookmarkStackPlan::Node::Kind::Folder);
    EXPECT_EQ(plan.nodes[2].title, "Empty"_string);
    EXPECT_EQ(plan.nodes[3].kind, BookmarkStackPlan::Node::Kind::Folder);
    EXPECT_EQ(plan.nodes[3].parent_index.value(), 0uz);
    EXPECT_EQ(plan.nodes[4].parent_index.value(), 3uz);
    EXPECT_EQ(plan.nodes[5].parent_index.value(), 3uz);
    EXPECT_EQ(plan.nodes[1].url.serialize(), plan.nodes[4].url.serialize());
    EXPECT_EQ(plan.activation_candidate.value(), 1uz);

    auto background = MUST(BookmarkStackPlan::build(root, BookmarkStackPlan::OpenMode::Background));
    EXPECT(!background.activation_candidate.has_value());
}

TEST_CASE(root_only_empty_folder_is_a_valid_plan)
{
    BookmarkItem::Folder root { .title = "Empty root"_string, .children = {} };
    auto plan = MUST(BookmarkStackPlan::build(root, BookmarkStackPlan::OpenMode::Foreground));
    EXPECT_EQ(plan.nodes.size(), 1uz);
    EXPECT_EQ(plan.nodes[0].kind, BookmarkStackPlan::Node::Kind::Folder);
    EXPECT(!plan.activation_candidate.has_value());

    auto cancelled = BookmarkStackPlan::build(root, BookmarkStackPlan::OpenMode::Foreground, [] { return true; });
    EXPECT(cancelled.is_error());
}

TEST_CASE(three_thousand_leaves_fit_with_a_single_foreground_candidate)
{
    BookmarkItem::Folder root { .title = "Large"_string, .children = {} };
    root.children.ensure_capacity(3000);
    for (size_t i = 0; i < 400; ++i) {
        auto id = MUST(String::formatted("bookmark-{}", i));
        root.children.append(make_bookmark(id.bytes_as_string_view(), "Leaf"sv, "https://bulk.example/"sv));
    }

    auto medium = MUST(BookmarkStackPlan::build(root, BookmarkStackPlan::OpenMode::Foreground));
    EXPECT_EQ(medium.nodes.size(), 401uz);
    EXPECT_EQ(medium.activation_candidate.value(), 1uz);
    for (size_t i = 400; i < 3000; ++i) {
        auto id = MUST(String::formatted("bookmark-{}", i));
        root.children.append(make_bookmark(id.bytes_as_string_view(), "Leaf"sv, "https://bulk.example/"sv));
    }

    auto foreground = MUST(BookmarkStackPlan::build(root, BookmarkStackPlan::OpenMode::Foreground));
    EXPECT_EQ(foreground.nodes.size(), 3001uz);
    EXPECT_EQ(foreground.activation_candidate.value(), 1uz);
    EXPECT_EQ(foreground.skipped_invalid_urls, 0uz);
    auto background = MUST(BookmarkStackPlan::build(root, BookmarkStackPlan::OpenMode::Background));
    EXPECT(!background.activation_candidate.has_value());
    EXPECT_EQ(background.nodes.size(), 3001uz);
}

TEST_CASE(unsupported_and_invalid_bookmarks_are_skipped_with_bounded_diagnostics)
{
    BookmarkItem::Folder root {
        .title = "Root"_string,
        .children = {
            make_bookmark("safe"sv, "Safe"sv, "https://safe.example/"sv),
            make_bookmark("external"sv, "External"sv, "javascript:alert(1)"sv),
            make_invalid_bookmark("invalid"sv, "Invalid"sv, {}),
        },
    };
    auto plan = MUST(BookmarkStackPlan::build(root, BookmarkStackPlan::OpenMode::Foreground));
    EXPECT_EQ(plan.nodes.size(), 2uz);
    EXPECT_EQ(plan.skipped_invalid_urls, 2uz);
    EXPECT_EQ(plan.diagnostics.size(), 2uz);
    EXPECT_EQ(plan.activation_candidate.value(), 1uz);

    BookmarkItem::Folder many_invalid { .title = "Many invalid"_string, .children = {} };
    for (size_t i = 0; i < 100; ++i) {
        auto id = MUST(String::formatted("external-{}", i));
        many_invalid.children.append(make_bookmark(id.bytes_as_string_view(), "External"sv, "javascript:alert(1)"sv));
    }
    auto bounded = MUST(BookmarkStackPlan::build(many_invalid, BookmarkStackPlan::OpenMode::Background));
    EXPECT_EQ(bounded.skipped_invalid_urls, 100uz);
    EXPECT_EQ(bounded.diagnostics.size(), 64uz);
}

TEST_CASE(cancellation_and_budgets_return_no_partial_plan)
{
    BookmarkItem::Folder root { .title = "Root"_string, .children = {} };
    root.children.ensure_capacity(400);
    for (size_t i = 0; i < 400; ++i) {
        auto id = MUST(String::formatted("bookmark-{}", i));
        root.children.append(make_bookmark(id.bytes_as_string_view(), "Leaf"sv, "https://budget.example/"sv));
    }

    size_t cancellation_checks = 0;
    auto cancelled = BookmarkStackPlan::build(root, BookmarkStackPlan::OpenMode::Foreground, [&] { return ++cancellation_checks == 8; });
    EXPECT(cancelled.is_error());

    BookmarkItem::Folder too_much_text { .title = MUST(String::repeated('x', (16uz * 1024 * 1024) + 1)), .children = {} };
    EXPECT(BookmarkStackPlan::build(too_much_text, BookmarkStackPlan::OpenMode::Background).is_error());
}

TEST_CASE(source_node_limit_counts_root_and_rejected_leaves)
{
    BookmarkItem invalid {
        .id = {},
        .date_added = {},
        .last_modified = {},
        .data = BookmarkItem::Bookmark {},
    };
    BookmarkItem::Folder root { .title = "Root"_string, .children = {} };
    root.children.ensure_capacity(100'000);
    for (size_t i = 0; i < 99'999; ++i)
        root.children.append(invalid);

    auto at_limit = BookmarkStackPlan::build(root, BookmarkStackPlan::OpenMode::Background);
    EXPECT(!at_limit.is_error());
    EXPECT_EQ(at_limit.value().skipped_invalid_urls, 99'999uz);

    root.children.append(invalid);
    EXPECT(BookmarkStackPlan::build(root, BookmarkStackPlan::OpenMode::Background).is_error());
}

TEST_CASE(excessive_nesting_is_rejected_iteratively)
{
    auto item = make_bookmark("leaf"sv, "Leaf"sv, "https://deep.example/"sv);
    for (size_t depth = 0; depth < 66; ++depth) {
        auto id = MUST(String::formatted("folder-{}", depth));
        Vector<BookmarkItem> child;
        child.append(move(item));
        item = make_folder(id.bytes_as_string_view(), "Nested"sv, move(child));
    }
    BookmarkItem::Folder root { .title = "Root"_string, .children = { move(item) } };
    EXPECT(BookmarkStackPlan::build(root, BookmarkStackPlan::OpenMode::Background).is_error());
}
