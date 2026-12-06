/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/LexicalPath.h>
#include <LibCore/Directory.h>
#include <LibCore/File.h>
#include <LibCore/StandardPaths.h>
#include <LibCore/System.h>
#include <LibFileSystem/FileSystem.h>
#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <LibWebView/FaviconStore.h>
#include <UI/Qt/BookmarkStore.h>

namespace Ladybird {

class BookmarkStoreTestAccess {
public:
    static ErrorOr<String> add_folder_with_bookmarks_failing_before_replace(BookmarkStore& store, Optional<String> title, Vector<BookmarkItem::Bookmark> bookmarks, Optional<String const&> target_folder_id)
    {
        return store.add_folder_with_bookmarks_impl(move(title), move(bookmarks), target_folder_id, []() -> ErrorOr<void> {
            return Error::from_string_literal("injected replacement failure");
        });
    }
};

}

using namespace Ladybird;

static ByteString test_root()
{
    return LexicalPath::join(Core::StandardPaths::tempfile_directory(), ByteString::formatted("test-bookmark-store-bulk-{}", Core::System::getpid())).string();
}

static void remove_test_root()
{
    if (FileSystem::exists(test_root()))
        MUST(FileSystem::remove(test_root(), FileSystem::RecursionMode::Allowed));
}

static URL::URL parse_url(StringView url)
{
    auto parsed = URL::Parser::basic_parse(url);
    VERIFY(parsed.has_value());
    return parsed.release_value();
}

TEST_CASE(bookmark_stack_folder_bulk_insert_is_atomic_and_preserves_order)
{
    remove_test_root();
    MUST(Core::Directory::create(test_root(), Core::Directory::CreateDirectories::Yes));
    auto path = LexicalPath::join(test_root(), "Bookmarks.json"sv).string();
    auto favicon_store = WebView::FaviconStore::create();
    auto store = BookmarkStore::create(path, *favicon_store);
    auto parent_folder_id = store.add_folder("Existing destination"_string);
    auto before = MUST(MUST(Core::File::open(path, Core::File::OpenMode::Read))->read_until_eof());

    Vector<BookmarkItem::Bookmark> bookmarks;
    auto duplicate_url = parse_url("https://bookmark-stack.example/duplicate"sv);
    bookmarks.append({ .url = duplicate_url, .title = "First copy"_string, .favicon_hash = {} });
    bookmarks.append({ .url = duplicate_url, .title = "Second copy"_string, .favicon_hash = {} });
    bookmarks.append({ .url = parse_url("https://bookmark-stack.example/last"sv), .title = "Last"_string, .favicon_hash = {} });

    auto failed = BookmarkStoreTestAccess::add_folder_with_bookmarks_failing_before_replace(store, "Stack export"_string, bookmarks, parent_folder_id);
    EXPECT(failed.is_error());
    EXPECT(store.find_item_by_id(parent_folder_id)->folder().children.is_empty());
    auto after_failure = MUST(MUST(Core::File::open(path, Core::File::OpenMode::Read))->read_until_eof());
    EXPECT_EQ(after_failure, before);
    auto reloaded_after_failure = BookmarkStore::create(path, *favicon_store);
    EXPECT(reloaded_after_failure.find_item_by_id(parent_folder_id)->folder().children.is_empty());

    Vector<BookmarkItem::Bookmark> oversized_bookmarks;
    oversized_bookmarks.append({
        .url = duplicate_url,
        .title = MUST(String::repeated('x', 6 * 1024 * 1024)),
        .favicon_hash = {},
    });
    auto oversized = store.add_folder_with_bookmarks("Oversized stack"_string, move(oversized_bookmarks), parent_folder_id);
    EXPECT(oversized.is_error());
    EXPECT(store.find_item_by_id(parent_folder_id)->folder().children.is_empty());
    auto after_oversized = MUST(MUST(Core::File::open(path, Core::File::OpenMode::Read))->read_until_eof());
    EXPECT_EQ(after_oversized, before);

    auto inserted_folder_id = MUST(store.add_folder_with_bookmarks("Stack export"_string, move(bookmarks), parent_folder_id));
    auto parent = store.find_item_by_id(parent_folder_id);
    EXPECT(parent.has_value());
    EXPECT(parent->is_folder());
    EXPECT_EQ(parent->folder().children.size(), 1u);
    auto const& exported_folder = parent->folder().children[0];
    EXPECT_EQ(exported_folder.id, inserted_folder_id);
    EXPECT(exported_folder.is_folder());
    EXPECT_EQ(exported_folder.folder().children.size(), 3u);
    EXPECT_EQ(exported_folder.folder().children[0].bookmark().url, duplicate_url);
    EXPECT_EQ(exported_folder.folder().children[0].bookmark().title, Optional<String> { "First copy"_string });
    EXPECT_EQ(exported_folder.folder().children[1].bookmark().url, duplicate_url);
    EXPECT_EQ(exported_folder.folder().children[1].bookmark().title, Optional<String> { "Second copy"_string });
    EXPECT_EQ(exported_folder.folder().children[2].bookmark().url, parse_url("https://bookmark-stack.example/last"sv));

    auto reloaded = BookmarkStore::create(path, *favicon_store);
    auto reloaded_parent = reloaded.find_item_by_id(parent_folder_id);
    EXPECT(reloaded_parent.has_value());
    EXPECT_EQ(reloaded_parent->folder().children.size(), 1u);
    auto const& reloaded_folder = reloaded_parent->folder().children[0];
    EXPECT_EQ(reloaded_folder.id, inserted_folder_id);
    EXPECT_EQ(reloaded_folder.folder().children.size(), 3u);
    EXPECT_EQ(reloaded_folder.folder().children[0].bookmark().url, duplicate_url);
    EXPECT_EQ(reloaded_folder.folder().children[1].bookmark().url, duplicate_url);
    EXPECT_EQ(reloaded_folder.folder().children[2].bookmark().url, parse_url("https://bookmark-stack.example/last"sv));

    auto empty_folder_id = MUST(store.add_folder_with_bookmarks("Empty stack export"_string, {}, {}));
    auto empty_folder = store.find_item_by_id(empty_folder_id);
    EXPECT(empty_folder.has_value());
    EXPECT(empty_folder->is_folder());
    EXPECT(empty_folder->folder().children.is_empty());
    auto reloaded_empty_store = BookmarkStore::create(path, *favicon_store);
    auto reloaded_empty_folder = reloaded_empty_store.find_item_by_id(empty_folder_id);
    EXPECT(reloaded_empty_folder.has_value());
    EXPECT(reloaded_empty_folder->is_folder());
    EXPECT(reloaded_empty_folder->folder().children.is_empty());
    remove_test_root();
}
