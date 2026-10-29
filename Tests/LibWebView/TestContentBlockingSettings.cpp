/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/LexicalPath.h>
#include <AK/StringBuilder.h>
#include <LibCore/Directory.h>
#include <LibCore/ResourceImplementationFile.h>
#include <LibCore/StandardPaths.h>
#include <LibCore/System.h>
#include <LibFileSystem/FileSystem.h>
#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <LibWebView/ContentBlockingCatalog.h>
#include <LibWebView/Settings.h>

static ByteString settings_path()
{
    return LexicalPath::join(Core::StandardPaths::tempfile_directory(), ByteString::formatted("test-content-blocking-settings-{}.json", Core::System::getpid())).string();
}

TEST_CASE(packaged_catalogs_reach_settings_without_duplicate_easylist_or_lost_choices)
{
    Core::ResourceImplementation::install(make<Core::ResourceImplementationFile>(MUST(String::from_utf8(TEST_RESOURCE_ROOT ""sv))));
    if (FileSystem::exists(settings_path()))
        MUST(FileSystem::remove(settings_path(), FileSystem::RecursionMode::Disallowed));

    String added_identifier;
    size_t initial_size = 0;
    {
        auto settings = WebView::Settings::create(settings_path());
        EXPECT(settings.content_blocker_lists().size() > 70u);
        initial_size = settings.content_blocker_lists().size();
        auto easylist = settings.content_blocker_list("easyList"sv);
        VERIFY(easylist.has_value());
        EXPECT(easylist->catalog_sources.contains_slow("Brave"_string));
        EXPECT(easylist->catalog_sources.contains_slow("uBlock Origin"_string));
        EXPECT(!easylist->enabled);
        EXPECT(!easylist->mirrors.is_empty());

        size_t easylist_count = 0;
        for (auto const& list : settings.content_blocker_lists()) {
            if (list.url == easylist->url || list.mirrors.contains_slow(*easylist->url))
                ++easylist_count;
            if (added_identifier.is_empty() && list.identifier.bytes_as_string_view().starts_with("catalog-"sv))
                added_identifier = list.identifier;
        }
        EXPECT_EQ(easylist_count, 1u);
        EXPECT(!added_identifier.is_empty());
        settings.set_content_blocker_list_enabled("easyList"sv, true);
        settings.set_content_blocker_list_enabled(added_identifier, true);
    }
    {
        auto reloaded = WebView::Settings::create(settings_path());
        EXPECT_EQ(reloaded.content_blocker_lists().size(), initial_size);
        EXPECT(reloaded.content_blocker_list("easyList"sv)->enabled);
        EXPECT(reloaded.content_blocker_list(added_identifier)->enabled);
        auto custom_id = reloaded.add_content_blocker_list("Personal list"_string, URL::Parser::basic_parse("https://custom.example/rules.txt"sv));
        EXPECT(reloaded.content_blocker_list(custom_id).has_value());
        EXPECT(!reloaded.content_blocker_list(custom_id)->built_in);
    }
    MUST(FileSystem::remove(settings_path(), FileSystem::RecursionMode::Disallowed));
}

TEST_CASE(dynamic_content_blocking_rules_validate_atomically_and_persist)
{
    auto path = settings_path();
    if (FileSystem::exists(path))
        MUST(FileSystem::remove(path, FileSystem::RecursionMode::Disallowed));

    auto settings = WebView::Settings::create(path);
    EXPECT(settings.dynamic_content_blocking_rules().is_empty());
    auto valid_rules = "example.com * image allow\n"_string;
    MUST(settings.set_dynamic_content_blocking_rules(valid_rules));
    EXPECT_EQ(settings.dynamic_content_blocking_rules(), valid_rules);

    auto rejected = settings.set_dynamic_content_blocking_rules("bad*hostname * image block\n"_string);
    EXPECT(rejected.is_error());
    EXPECT_EQ(settings.dynamic_content_blocking_rules(), valid_rules);

    StringBuilder oversized_rules;
    oversized_rules.append_repeated(' ', 1024 * 1024 + 1);
    EXPECT(settings.set_dynamic_content_blocking_rules(MUST(oversized_rules.to_string())).is_error());
    EXPECT_EQ(settings.dynamic_content_blocking_rules(), valid_rules);

    auto reloaded = WebView::Settings::create(path);
    EXPECT_EQ(reloaded.dynamic_content_blocking_rules(), valid_rules);
    MUST(FileSystem::remove(path, FileSystem::RecursionMode::Disallowed));
}

TEST_CASE(dynamic_content_blocking_rules_keep_memory_when_persistence_fails)
{
    auto path = settings_path();
    if (FileSystem::exists(path))
        MUST(FileSystem::remove(path, FileSystem::RecursionMode::Allowed));

    auto settings = WebView::Settings::create(path);
    auto valid_rules = "example.com * image allow\n"_string;
    MUST(settings.set_dynamic_content_blocking_rules(valid_rules));

    MUST(FileSystem::remove(path, FileSystem::RecursionMode::Disallowed));
    {
        auto path_is_directory = MUST(Core::Directory::create(path, Core::Directory::CreateDirectories::Yes));
        EXPECT(path_is_directory.fd() >= 0);
        auto failed_write = settings.set_dynamic_content_blocking_rules("example.com * image block\n"_string);
        EXPECT(failed_write.is_error());
        EXPECT_EQ(settings.dynamic_content_blocking_rules(), valid_rules);
    }
    MUST(FileSystem::remove(path, FileSystem::RecursionMode::Allowed));
}

TEST_CASE(remerging_catalog_metadata_preserves_existing_identifier_and_enabled_state)
{
    auto settings = WebView::Settings::create(settings_path());
    auto catalog = MUST(WebView::ContentBlockingCatalog::from_upstream_json("[]"sv, R"({"easylist":{
        "content":"filters", "title":"Alternate title",
        "contentURL":["https://easylist.to/easylist/easylist.txt", "https://new-mirror.example/easylist.txt"]
    }})"sv));
    settings.set_content_blocker_list_enabled("easyList"sv, true);
    auto size_before = settings.content_blocker_lists().size();
    settings.merge_content_blocking_catalog(catalog);
    settings.merge_content_blocking_catalog(catalog);
    EXPECT_EQ(settings.content_blocker_lists().size(), size_before);
    EXPECT(settings.content_blocker_list("easyList"sv)->enabled);
    EXPECT_EQ(settings.content_blocker_list("easyList"sv)->name, "EasyList"sv);
    if (FileSystem::exists(settings_path()))
        MUST(FileSystem::remove(settings_path(), FileSystem::RecursionMode::Disallowed));
}
