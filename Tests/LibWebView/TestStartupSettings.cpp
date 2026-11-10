/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/LexicalPath.h>
#include <LibCore/File.h>
#include <LibCore/StandardPaths.h>
#include <LibCore/System.h>
#include <LibFileSystem/FileSystem.h>
#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <LibWebView/Settings.h>

namespace WebView {

class SettingsTestAccess {
public:
    static ErrorOr<void> set_hibernation_site_excluded_with_injected_pre_replace_failure(Settings& settings, URL::URL const& url, bool excluded)
    {
        return settings.set_hibernation_site_excluded_impl(url, excluded, []() -> ErrorOr<void> {
            return Error::from_string_literal("Injected failure immediately before settings replacement");
        });
    }
};

}

static ByteString settings_path()
{
    return LexicalPath::join(Core::StandardPaths::tempfile_directory(), ByteString::formatted("test-startup-settings-{}.json", Core::System::getpid())).string();
}

static void remove_settings_file()
{
    if (FileSystem::exists(settings_path()))
        MUST(FileSystem::remove(settings_path(), FileSystem::RecursionMode::Disallowed));
}

static void write_settings_file(StringView contents)
{
    auto file = MUST(Core::File::open(settings_path(), Core::File::OpenMode::Write));
    MUST(file->write_until_depleted(contents.bytes()));
}

TEST_CASE(restoring_the_previous_session_is_on_for_a_new_profile)
{
    remove_settings_file();

    auto settings = WebView::Settings::create(settings_path());
    EXPECT(settings.restore_previous_session());
}

TEST_CASE(new_profiles_default_to_the_dashboard_but_persisted_new_tab_urls_are_preserved)
{
    remove_settings_file();

    auto fresh_settings = WebView::Settings::create(settings_path());
    EXPECT_EQ(fresh_settings.new_tab_page_url().serialize(), "about:newtab"sv);

    write_settings_file(R"({"newTabPageURL":"about:blank"})"sv);
    auto saved_blank = WebView::Settings::create(settings_path());
    EXPECT_EQ(saved_blank.new_tab_page_url().serialize(), "about:blank"sv);

    write_settings_file(R"({"newTabPageURL":"https://example.test/custom"})"sv);
    auto saved_custom = WebView::Settings::create(settings_path());
    EXPECT_EQ(saved_custom.new_tab_page_url().serialize(), "https://example.test/custom"sv);
    remove_settings_file();
}

TEST_CASE(restoring_the_previous_session_is_persistent)
{
    remove_settings_file();

    {
        auto settings = WebView::Settings::create(settings_path());
        settings.set_restore_previous_session(true);
    }

    {
        auto settings = WebView::Settings::create(settings_path());
        EXPECT(settings.restore_previous_session());
        settings.set_restore_previous_session(false);
    }

    auto settings = WebView::Settings::create(settings_path());
    EXPECT(!settings.restore_previous_session());
    remove_settings_file();
}

TEST_CASE(a_non_boolean_saved_value_uses_the_new_profile_default)
{
    remove_settings_file();
    write_settings_file(R"({"restorePreviousSession":"yes"})"sv);

    auto settings = WebView::Settings::create(settings_path());
    EXPECT(settings.restore_previous_session());
    remove_settings_file();
}

static URL::URL parse_settings_url(StringView input)
{
    auto parsed = URL::Parser::basic_parse(input);
    VERIFY(parsed.has_value());
    return parsed.release_value();
}

TEST_CASE(hibernation_site_exclusion_uses_canonical_exact_http_host_and_persists)
{
    remove_settings_file();
    auto installed_url = parse_settings_url("HTTPS://Example.COM.:8443/page"sv);
    auto same_host = parse_settings_url("http://example.com/another"sv);
    auto subdomain = parse_settings_url("https://sub.example.com/"sv);
    auto file_url = parse_settings_url("file:///tmp/page"sv);

    {
        auto settings = WebView::Settings::create(settings_path());
        EXPECT(!settings.is_hibernation_site_excluded(installed_url));
#if defined(AK_OS_WINDOWS)
        EXPECT(settings.set_hibernation_site_excluded(installed_url, true).is_error());
        EXPECT(!settings.is_hibernation_site_excluded(installed_url));
#else
        MUST(settings.set_hibernation_site_excluded(installed_url, true));
        EXPECT(settings.is_hibernation_site_excluded(installed_url));
        EXPECT(settings.is_hibernation_site_excluded(same_host));
        EXPECT(!settings.is_hibernation_site_excluded(subdomain));
        EXPECT(settings.set_hibernation_site_excluded(file_url, true).is_error());
        MUST(settings.set_hibernation_site_excluded(installed_url, true));
#endif
    }

    auto restored = WebView::Settings::create(settings_path());
#if defined(AK_OS_WINDOWS)
    EXPECT(!restored.is_hibernation_site_excluded(same_host));
#else
    EXPECT(restored.is_hibernation_site_excluded(same_host));
    EXPECT(!restored.is_hibernation_site_excluded(subdomain));
    MUST(restored.set_hibernation_site_excluded(same_host, false));
    EXPECT(!restored.is_hibernation_site_excluded(installed_url));
#endif
    remove_settings_file();
}

TEST_CASE(hibernation_site_exclusion_list_is_bounded_and_deduplicated)
{
    remove_settings_file();
    auto settings = WebView::Settings::create(settings_path());
    auto tab_settings = settings.tab_settings();
    for (size_t i = 0; i < 256; ++i)
        tab_settings.hibernation_site_exclusions.set(MUST(String::formatted("host{}.example.test", i)));
    settings.set_tab_settings(move(tab_settings));
    EXPECT_EQ(settings.tab_settings().hibernation_site_exclusions.size(), 256u);

    auto overflow = parse_settings_url("https://overflow.example.test/"sv);
    EXPECT(settings.set_hibernation_site_excluded(overflow, true).is_error());
    auto duplicate = parse_settings_url("http://HOST1.example.test/path"sv);
    MUST(settings.set_hibernation_site_excluded(duplicate, true));
    EXPECT_EQ(settings.tab_settings().hibernation_site_exclusions.size(), 256u);
    remove_settings_file();
}

TEST_CASE(hibernation_site_write_failure_keeps_previous_value)
{
    auto settings = WebView::Settings::create(Core::StandardPaths::tempfile_directory());
    auto site = parse_settings_url("https://write-failure.example.test/"sv);
    EXPECT(!settings.is_hibernation_site_excluded(site));
    auto result = settings.set_hibernation_site_excluded(site, true);
    EXPECT(result.is_error());
    EXPECT(!settings.is_hibernation_site_excluded(site));
}

TEST_CASE(hibernation_site_pre_replace_failure_preserves_file_and_memory)
{
#if defined(AK_OS_WINDOWS)
    return;
#else
    remove_settings_file();
    auto settings = WebView::Settings::create(settings_path());
    auto previous_site = parse_settings_url("https://previous.example.test/"sv);
    auto candidate_site = parse_settings_url("https://candidate.example.test/"sv);
    MUST(settings.set_hibernation_site_excluded(previous_site, true));

    auto read_settings_bytes = [] {
        auto file = MUST(Core::File::open(settings_path(), Core::File::OpenMode::Read));
        return MUST(file->read_until_eof());
    };
    auto previous_bytes = read_settings_bytes();
    auto result = WebView::SettingsTestAccess::set_hibernation_site_excluded_with_injected_pre_replace_failure(settings, candidate_site, true);
    EXPECT(result.is_error());
    EXPECT(settings.is_hibernation_site_excluded(previous_site));
    EXPECT(!settings.is_hibernation_site_excluded(candidate_site));
    EXPECT_EQ(read_settings_bytes(), previous_bytes);
    remove_settings_file();
#endif
}
