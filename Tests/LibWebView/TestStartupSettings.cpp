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
#include <LibWebView/BrowsingSession.h>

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

static URL::URL parse_settings_url(StringView input);

TEST_CASE(custom_search_engine_nicknames_migrate_safely_and_preserve_selection_identity)
{
    remove_settings_file();
    write_settings_file(R"({"searchEngine":{"custom":[{"id":"custom:legacy-one","name":"My Search","url":"https://one.example.test/?q=%s"},{"id":"custom:legacy-two","name":"My-Search","url":"https://two.example.test/?q=%s"},{"id":"custom:legacy-invalid","name":"Legacy@Provider","url":"https://legacy.example.test/?q=%s","nickname":"legacy@provider"}],"defaultEngineId":"custom:legacy-invalid"}})"sv);

    auto settings = WebView::Settings::create(settings_path());
    auto first = settings.find_search_engine_by_id("custom:legacy-one"sv);
    auto second = settings.find_search_engine_by_id("custom:legacy-two"sv);
    auto legacy_invalid = settings.find_search_engine_by_id("custom:legacy-invalid"sv);
    VERIFY(first.has_value());
    VERIFY(second.has_value());
    VERIFY(legacy_invalid.has_value());
    EXPECT_EQ(first->nickname, "my-search"sv);
    EXPECT_EQ(second->nickname, "my-search-2"sv);
    EXPECT_EQ(legacy_invalid->nickname, "legacy-provider"sv);
    VERIFY(settings.search_engine_settings().engine.has_value());
    EXPECT_EQ(settings.search_engine_settings().engine->id, "custom:legacy-invalid"sv);
    EXPECT_EQ(settings.search_engine_settings().engine->nickname, "legacy-provider"sv);

    auto edited = *legacy_invalid;
    edited.query_url = "https://updated.example.test/?q=%s"_string;
    EXPECT(!settings.update_custom_search_engine(move(edited)).is_error());
    auto selected_query = settings.resolve_search_query(WebView::IsPrivate::No, "term"sv);
    VERIFY(selected_query.has_value());
    EXPECT_EQ(selected_query->engine.query_url, "https://updated.example.test/?q=%s"sv);
    EXPECT_EQ(settings.search_engine_settings().engine->id, "custom:legacy-invalid"sv);
    remove_settings_file();
}

TEST_CASE(custom_search_engine_reset_writes_profile_backup_before_removing_custom_engine)
{
    remove_settings_file();
    write_settings_file(R"({"searchEngine":{"custom":[{"id":"custom:backup","name":"Backup Search","url":"https://backup.example.test/?q=%s","nickname":"backup"}],"defaultEngineId":"custom:backup"}})"sv);
    auto settings = WebView::Settings::create(settings_path());
    VERIFY(settings.find_search_engine_by_id("custom:backup"sv).has_value());

    auto backup_path = settings.reset_search_engines_with_profile_backup();
    VERIFY(!backup_path.is_error());
    EXPECT(FileSystem::exists(backup_path.value()));
    EXPECT(!settings.find_search_engine_by_id("custom:backup"sv).has_value());
    auto backup = MUST(Core::File::open(backup_path.value(), Core::File::OpenMode::Read));
    auto contents = ByteString::copy(MUST(backup->read_until_eof()));
    EXPECT(contents.contains("custom:backup"sv));
    backup->close();
    MUST(FileSystem::remove(backup_path.value(), FileSystem::RecursionMode::Disallowed));
    remove_settings_file();
}

TEST_CASE(custom_search_engine_nicknames_reject_invalid_tokens_and_generate_unique_fallbacks)
{
    remove_settings_file();
    auto settings = WebView::Settings::create(settings_path());
    EXPECT(!WebView::is_valid_search_engine_nickname("search name"sv));
    EXPECT(!WebView::is_valid_search_engine_nickname("search@"sv));
    EXPECT(!WebView::is_valid_search_engine_nickname("abcdefghijklmnopqrstuvwxyzabcdefg"sv));
    EXPECT(WebView::is_valid_search_engine_nickname("search_2.test"sv));

    WebView::SearchEngine invalid {
        .name = "Invalid nickname provider"_string,
        .query_url = "https://invalid.example.test/?q=%s"_string,
        .id = "custom:invalid-nickname"_string,
        .nickname = "invalid@nickname"_string,
    };
    EXPECT(settings.add_custom_search_engine(move(invalid)).is_error());

    WebView::SearchEngine legacy_one {
        .name = "Legacy Search"_string,
        .query_url = "https://legacy-one.example.test/?q=%s"_string,
        .id = "custom:legacy-fallback-one"_string,
    };
    WebView::SearchEngine legacy_two {
        .name = "Legacy-Search"_string,
        .query_url = "https://legacy-two.example.test/?q=%s"_string,
        .id = "custom:legacy-fallback-two"_string,
    };
    EXPECT(!settings.add_custom_search_engine(move(legacy_one)).is_error());
    EXPECT(!settings.add_custom_search_engine(move(legacy_two)).is_error());
    WebView::SearchEngine legacy_local_collision {
        .name = "Bookmarks"_string,
        .query_url = "https://local-collision.example.test/?q=%s"_string,
        .id = "custom:legacy-local-collision"_string,
    };
    EXPECT(!settings.add_custom_search_engine(move(legacy_local_collision)).is_error());
    auto migrated_one = settings.find_search_engine_by_id("custom:legacy-fallback-one"sv);
    auto migrated_two = settings.find_search_engine_by_id("custom:legacy-fallback-two"sv);
    auto migrated_local = settings.find_search_engine_by_id("custom:legacy-local-collision"sv);
    VERIFY(migrated_one.has_value());
    VERIFY(migrated_two.has_value());
    VERIFY(migrated_local.has_value());
    EXPECT_EQ(migrated_one->nickname, "legacy-search"sv);
    EXPECT_EQ(migrated_two->nickname, "legacy-search-2"sv);
    EXPECT_EQ(migrated_local->nickname, "bookmarks-2"sv);
    remove_settings_file();
}

TEST_CASE(local_search_scopes_resolve_independently_of_remote_search_field_suggestions)
{
    remove_settings_file();
    auto settings = WebView::Settings::create(settings_path());
    EXPECT(!settings.search_engine_settings().search_field_suggestions_enabled);
    auto local_query = settings.resolve_local_search_query("@tabs documentation"sv);
    VERIFY(local_query.has_value());
    EXPECT_EQ(local_query->scope, WebView::LocalSearchScope::Tabs);
    EXPECT_EQ(local_query->query, "documentation"sv);
    remove_settings_file();
}

TEST_CASE(new_profiles_start_at_the_start_page_by_default)
{
    remove_settings_file();

    auto settings = WebView::Settings::create(settings_path());
    EXPECT(!settings.restore_previous_session());
    EXPECT_EQ(settings.startup_settings().mode, WebView::StartupMode::StartPage);
}

TEST_CASE(new_profiles_default_to_the_dashboard_but_persisted_new_tab_urls_are_preserved)
{
    remove_settings_file();

    auto fresh_settings = WebView::Settings::create(settings_path());
    EXPECT_EQ(fresh_settings.new_tab_page_mode(), WebView::NewTabPageMode::Dashboard);
    EXPECT_EQ(fresh_settings.new_tab_page_url().serialize(), "about:newtab"sv);

    write_settings_file(R"({"newTabPageURL":"about:blank"})"sv);
    auto saved_blank = WebView::Settings::create(settings_path());
    EXPECT_EQ(saved_blank.new_tab_page_url().serialize(), "about:blank"sv);

    write_settings_file(R"({"newTabPageURL":"https://example.test/custom"})"sv);
    auto saved_custom = WebView::Settings::create(settings_path());
    EXPECT_EQ(saved_custom.new_tab_page_url().serialize(), "https://example.test/custom"sv);
    remove_settings_file();
}

TEST_CASE(new_tab_page_modes_keep_legacy_url_callers_and_follow_homepage_changes)
{
    remove_settings_file();
    auto homepage = parse_settings_url("https://home.example.test/"sv);
    auto custom = parse_settings_url("https://newtab.example.test/"sv);

    {
        auto settings = WebView::Settings::create(settings_path());
        EXPECT_EQ(settings.new_tab_page_mode(), WebView::NewTabPageMode::Dashboard);
        EXPECT_EQ(settings.new_tab_page_url().serialize(), "about:newtab"sv);

        auto startup = settings.startup_settings();
        startup.new_tab_page_mode = WebView::NewTabPageMode::Homepage;
        startup.homepage_url = homepage;
        settings.set_startup_settings(move(startup));
        EXPECT_EQ(settings.new_tab_page_url().serialize(), homepage.serialize());
        auto homepage_reload = WebView::Settings::create(settings_path());
        EXPECT_EQ(homepage_reload.new_tab_page_mode(), WebView::NewTabPageMode::Homepage);
        EXPECT_EQ(homepage_reload.new_tab_page_url().serialize(), homepage.serialize());
        auto homepage_update = settings.startup_settings();
        homepage_update.homepage_url = custom;
        settings.set_startup_settings(move(homepage_update));
        EXPECT_EQ(settings.new_tab_page_url().serialize(), custom.serialize());

        startup = settings.startup_settings();
        startup.new_tab_page_mode = WebView::NewTabPageMode::Specific;
        startup.specific_new_tab_page_url = custom;
        settings.set_startup_settings(move(startup));
        EXPECT_EQ(settings.new_tab_page_url().serialize(), custom.serialize());

        // Existing consumers still select an explicit new-tab URL through the legacy setter.
        settings.set_new_tab_page_url(homepage);
        EXPECT_EQ(settings.new_tab_page_mode(), WebView::NewTabPageMode::Specific);
        EXPECT_EQ(settings.new_tab_page_url().serialize(), homepage.serialize());
    }

    auto reloaded = WebView::Settings::create(settings_path());
    EXPECT_EQ(reloaded.new_tab_page_mode(), WebView::NewTabPageMode::Specific);
    EXPECT_EQ(reloaded.new_tab_page_url().serialize(), homepage.serialize());
    remove_settings_file();
}

TEST_CASE(legacy_blank_and_custom_new_tab_urls_migrate_to_named_modes)
{
    remove_settings_file();
    write_settings_file(R"({"newTabPageURL":"about:blank"})"sv);
    auto blank = WebView::Settings::create(settings_path());
    EXPECT_EQ(blank.new_tab_page_mode(), WebView::NewTabPageMode::Blank);
    EXPECT_EQ(blank.new_tab_page_url().serialize(), "about:blank"sv);

    write_settings_file(R"({"newTabPageURL":"https://example.test/custom"})"sv);
    auto custom = WebView::Settings::create(settings_path());
    EXPECT_EQ(custom.new_tab_page_mode(), WebView::NewTabPageMode::Specific);
    EXPECT_EQ(custom.new_tab_page_url().serialize(), "https://example.test/custom"sv);
    remove_settings_file();
}

TEST_CASE(lazy_background_restore_preference_persists)
{
    remove_settings_file();
    {
        auto settings = WebView::Settings::create(settings_path());
        EXPECT(settings.startup_settings().lazy_restore_tabs);
        auto startup = settings.startup_settings();
        startup.lazy_restore_tabs = false;
        settings.set_startup_settings(move(startup));
    }
    auto reloaded = WebView::Settings::create(settings_path());
    EXPECT(!reloaded.startup_settings().lazy_restore_tabs);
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

TEST_CASE(a_non_boolean_legacy_startup_value_uses_the_start_page_default)
{
    remove_settings_file();
    write_settings_file(R"({"restorePreviousSession":"yes"})"sv);

    auto settings = WebView::Settings::create(settings_path());
    EXPECT(!settings.restore_previous_session());
    EXPECT_EQ(settings.startup_settings().mode, WebView::StartupMode::StartPage);
    remove_settings_file();
}

TEST_CASE(legacy_restore_true_migrates_to_last_session)
{
    remove_settings_file();
    write_settings_file(R"({"restorePreviousSession":true})"sv);

    auto settings = WebView::Settings::create(settings_path());
    EXPECT(settings.restore_previous_session());
    EXPECT_EQ(settings.startup_settings().mode, WebView::StartupMode::LastSession);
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

TEST_CASE(legacy_vertical_tab_setters_and_stale_webui_payloads_preserve_layout_intent)
{
    remove_settings_file();
    {
        auto settings = WebView::Settings::create(settings_path());
        auto tabs = settings.tab_settings();
        tabs.active_tab_minimum_width = 132;
        tabs.stacking_drop_delay_ms = 777;
        tabs.vertical_tabs_enabled = true;
        tabs.vertical_tabs_position = WebView::VerticalTabsPosition::Left;
        settings.set_tab_settings(tabs);
        EXPECT_EQ(settings.tab_settings().tab_bar_position, WebView::TabBarPosition::Left);

        tabs = settings.tab_settings();
        tabs.vertical_tabs_position = WebView::VerticalTabsPosition::Right;
        settings.set_tab_settings(tabs);
        EXPECT_EQ(settings.tab_settings().tab_bar_position, WebView::TabBarPosition::Right);

        tabs = settings.tab_settings();
        tabs.vertical_tabs_enabled = false;
        settings.set_tab_settings(tabs);
        EXPECT_EQ(settings.tab_settings().tab_bar_position, WebView::TabBarPosition::Top);
        EXPECT_EQ(settings.tab_settings().active_tab_minimum_width, 132);
        EXPECT_EQ(settings.tab_settings().stacking_drop_delay_ms, 777);
    }
    {
        auto settings = WebView::Settings::create(settings_path());
        EXPECT_EQ(settings.tab_settings().tab_bar_position, WebView::TabBarPosition::Top);
        EXPECT_EQ(settings.tab_settings().active_tab_minimum_width, 132);
        EXPECT_EQ(settings.tab_settings().stacking_drop_delay_ms, 777);

        auto current_json = settings.serialize_json();
        auto tab_json = current_json.as_object().get_object("tabs"sv).value();
        // Simulate tabs.js returning its full settings object with the prior canonical value,
        // while a legacy control changed the vertical position.
        tab_json.set("verticalTabsEnabled"sv, true);
        tab_json.set("verticalTabsPosition"sv, "right"sv);
        auto parsed = WebView::Settings::parse_tab_settings(JsonValue { tab_json }, settings.tab_settings());
        EXPECT_EQ(parsed.tab_bar_position, WebView::TabBarPosition::Right);
        EXPECT_EQ(parsed.active_tab_minimum_width, 132);
        EXPECT_EQ(parsed.stacking_drop_delay_ms, 777);

        // An explicitly changed canonical value wins over untouched legacy aliases.
        tab_json.set("tabBarPosition"sv, "bottom"sv);
        parsed = WebView::Settings::parse_tab_settings(JsonValue { tab_json }, settings.tab_settings());
        EXPECT_EQ(parsed.tab_bar_position, WebView::TabBarPosition::Bottom);
        settings.set_tab_settings(parsed);

        // An invalid canonical string is treated as absent, so an intentional valid legacy edit still applies.
        tab_json.set("tabBarPosition"sv, "not-a-position"sv);
        tab_json.set("verticalTabsEnabled"sv, true);
        tab_json.set("verticalTabsPosition"sv, "left"sv);
        parsed = WebView::Settings::parse_tab_settings(JsonValue { tab_json }, settings.tab_settings());
        EXPECT_EQ(parsed.tab_bar_position, WebView::TabBarPosition::Left);
    }
    {
        auto reloaded = WebView::Settings::create(settings_path());
        EXPECT_EQ(reloaded.tab_settings().tab_bar_position, WebView::TabBarPosition::Bottom);
        EXPECT_EQ(reloaded.tab_settings().active_tab_minimum_width, 132);
        EXPECT_EQ(reloaded.tab_settings().stacking_drop_delay_ms, 777);

        auto tabs = reloaded.tab_settings();
        tabs.everything_in_sidebar = true;
        reloaded.set_tab_settings(tabs);
        EXPECT_EQ(reloaded.tab_settings().tab_bar_position, WebView::TabBarPosition::Left);
        tabs = reloaded.tab_settings();
        tabs.tab_bar_position = WebView::TabBarPosition::Bottom;
        reloaded.set_tab_settings(tabs);
        EXPECT_EQ(reloaded.tab_settings().tab_bar_position, WebView::TabBarPosition::Bottom);
        EXPECT(!reloaded.tab_settings().everything_in_sidebar);
        tabs = reloaded.tab_settings();
        tabs.tab_bar_position = WebView::TabBarPosition::Right;
        reloaded.set_tab_settings(tabs);
        EXPECT_EQ(reloaded.tab_settings().tab_bar_position, WebView::TabBarPosition::Right);
        tabs = reloaded.tab_settings();
        tabs.tab_bar_position = WebView::TabBarPosition::Top;
        reloaded.set_tab_settings(tabs);
        EXPECT_EQ(reloaded.tab_settings().tab_bar_position, WebView::TabBarPosition::Top);
    }
    remove_settings_file();
}

TEST_CASE(tab_rows_default_below_address_and_persist_the_top_preference)
{
    remove_settings_file();
    write_settings_file(R"({"tabs":{"tabBarPosition":"top"}})"sv);
    {
        auto settings = WebView::Settings::create(settings_path());
        EXPECT(!settings.tab_settings().tabs_on_top);
        auto tabs = settings.tab_settings();
        tabs.tabs_on_top = true;
        settings.set_tab_settings(tabs);
        EXPECT(settings.tab_settings().tabs_on_top);
    }
    {
        auto reloaded = WebView::Settings::create(settings_path());
        EXPECT(reloaded.tab_settings().tabs_on_top);
    }
    remove_settings_file();
}

TEST_CASE(legacy_startup_custom_url_migrates_to_start_page)
{
    remove_settings_file();
    write_settings_file(R"({"restorePreviousSession":false,"newTabPageURL":"https://example.test/custom"})"sv);
    auto settings = WebView::Settings::create(settings_path());
    EXPECT_EQ(settings.startup_settings().mode, WebView::StartupMode::StartPage);
    EXPECT_EQ(settings.startup_settings().start_page_url.serialize(), "https://example.test/custom"sv);
    remove_settings_file();
}

TEST_CASE(unknown_settings_members_roundtrip)
{
    remove_settings_file();
    write_settings_file(R"({"appearance":{"futureAppearance":"keep-appearance"},"tabs":{"futureTabs":"keep-tabs"},"startup":{"mode":"start-page","futureStartup":"keep-startup"}})"sv);

    {
        auto settings = WebView::Settings::create(settings_path());
        settings.set_tab_settings(settings.tab_settings());
    }
    auto settings = WebView::Settings::create(settings_path());
    auto serialized = settings.serialize_json();
    auto appearance = serialized.as_object().get_object("appearance"sv).value();
    auto tabs = serialized.as_object().get_object("tabs"sv).value();
    auto startup = serialized.as_object().get_object("startup"sv).value();
    EXPECT_EQ(appearance.get_string("futureAppearance"sv).value_or(String {}), "keep-appearance"sv);
    EXPECT_EQ(tabs.get_string("futureTabs"sv).value_or(String {}), "keep-tabs"sv);
    EXPECT_EQ(startup.get_string("futureStartup"sv).value_or(String {}), "keep-startup"sv);
    remove_settings_file();
}

TEST_CASE(tab_state_settings_preserve_legacy_defaults_and_roundtrip_new_modes)
{
    WebView::TabSettings legacy;
    auto parsed = WebView::Settings::parse_tab_settings(JsonValue { JsonObject {} }, legacy);
    EXPECT_EQ(parsed.audio_policy, WebView::TabAudioPolicy::PlayAll);
    EXPECT_EQ(parsed.cycle_order, WebView::TabCycleOrder::TabOrder);
    EXPECT_EQ(parsed.cycler_presentation, WebView::TabCyclerPresentation::List);
    EXPECT(parsed.align_next_close_button);
    EXPECT(!parsed.auto_open_stack_editor);
    EXPECT(!parsed.tiling_enabled);
    EXPECT(parsed.show_title_bar_on_each_tile);

    JsonObject input;
    input.set("audioPolicy"sv, "prioritize-active"sv);
    input.set("cycleOrder"sv, "recently-used"sv);
    input.set("cyclerPresentation"sv, "thumbnails"sv);
    input.set("loadProgressMode"sv, "progress-bar"sv);
    input.set("showTabPreviewPopup"sv, false);
    input.set("showTabThumbnails"sv, true);
    input.set("showTabMemoryUsage"sv, true);
    input.set("dimHibernatedTabs"sv, false);
    input.set("detectPageTitleNotifications"sv, true);
    input.set("showUnreadIndicators"sv, true);
    input.set("unreadIndicatorStyle"sv, "corner"sv);
    input.set("inactiveTabDays"sv, 12);
    input.set("removeTabSpacingMaximized"sv, true);
    input.set("alignNextCloseButton"sv, false);
    input.set("autoOpenStackEditor"sv, true);
    input.set("switchTabsByScrolling"sv, true);
    input.set("minimizeActiveTab"sv, true);
    input.set("tabSelectionEnabled"sv, false);
    input.set("includeActiveTabInInitialSelection"sv, false);
    input.set("tilingEnabled"sv, true);
    input.set("showTitleBarOnEachTile"sv, false);
    parsed = WebView::Settings::parse_tab_settings(JsonValue { input }, legacy);
    EXPECT_EQ(parsed.audio_policy, WebView::TabAudioPolicy::PrioritizeActive);
    EXPECT_EQ(parsed.cycle_order, WebView::TabCycleOrder::RecentlyUsed);
    EXPECT_EQ(parsed.cycler_presentation, WebView::TabCyclerPresentation::Thumbnails);
    EXPECT_EQ(parsed.load_progress_mode, WebView::TabLoadProgressMode::ProgressBar);
    EXPECT(!parsed.show_tab_preview_popup);
    EXPECT(parsed.show_tab_thumbnails);
    EXPECT(parsed.show_tab_memory_usage);
    EXPECT(!parsed.dim_hibernated_tabs);
    EXPECT(parsed.detect_page_title_notifications);
    EXPECT(parsed.show_unread_indicators);
    EXPECT_EQ(parsed.unread_indicator_style, WebView::TabUnreadIndicatorStyle::Corner);
    EXPECT_EQ(parsed.inactive_tab_days, 12);
    EXPECT(parsed.remove_tab_spacing_maximized);
    EXPECT(!parsed.align_next_close_button);
    EXPECT(parsed.auto_open_stack_editor);
    EXPECT(parsed.switch_tabs_by_scrolling);
    EXPECT(parsed.minimize_active_tab);
    EXPECT(!parsed.tab_selection_enabled);
    EXPECT(!parsed.include_active_tab_in_initial_selection);
    EXPECT(parsed.tiling_enabled);
    EXPECT(!parsed.show_title_bar_on_each_tile);

    remove_settings_file();
    {
        auto settings = WebView::Settings::create(settings_path());
        settings.set_tab_settings(parsed);
    }
    auto reloaded = WebView::Settings::create(settings_path());
    EXPECT_EQ(reloaded.tab_settings().audio_policy, WebView::TabAudioPolicy::PrioritizeActive);
    EXPECT_EQ(reloaded.tab_settings().cycle_order, WebView::TabCycleOrder::RecentlyUsed);
    EXPECT_EQ(reloaded.tab_settings().cycler_presentation, WebView::TabCyclerPresentation::Thumbnails);
    EXPECT_EQ(reloaded.tab_settings().load_progress_mode, WebView::TabLoadProgressMode::ProgressBar);
    EXPECT_EQ(reloaded.tab_settings().inactive_tab_days, 12);
    remove_settings_file();
}

TEST_CASE(tab_state_settings_reject_unknown_enums_and_bound_inactive_age)
{
    JsonObject input;
    input.set("audioPolicy"sv, "mute-everything"sv);
    input.set("cycleOrder"sv, "random"sv);
    input.set("cyclerPresentation"sv, "all-pages"sv);
    input.set("loadProgressMode"sv, "blink"sv);
    input.set("inactiveTabDays"sv, 0);

    auto parsed = WebView::Settings::parse_tab_settings(JsonValue { input }, WebView::TabSettings {});
    EXPECT_EQ(parsed.audio_policy, WebView::TabAudioPolicy::PlayAll);
    EXPECT_EQ(parsed.cycle_order, WebView::TabCycleOrder::TabOrder);
    EXPECT_EQ(parsed.cycler_presentation, WebView::TabCyclerPresentation::List);
    EXPECT_EQ(parsed.load_progress_mode, WebView::TabLoadProgressMode::FaviconSpinner);
    EXPECT_EQ(parsed.inactive_tab_days, 1);

    input.set("inactiveTabDays"sv, 50000);
    parsed = WebView::Settings::parse_tab_settings(JsonValue { input }, WebView::TabSettings {});
    EXPECT_EQ(parsed.inactive_tab_days, 3650);
}

TEST_CASE(tab_audio_policy_suppression_respects_manual_mute_and_audibility)
{
    WebView::TabSettings settings;
    EXPECT(!settings.suppresses_background_audio(false, false));
    EXPECT(!settings.suppresses_background_audio(true, false));

    settings.audio_policy = WebView::TabAudioPolicy::OnlyActive;
    EXPECT(settings.suppresses_background_audio(false, false));
    EXPECT(settings.suppresses_background_audio(true, true));

    settings.audio_policy = WebView::TabAudioPolicy::PrioritizeActive;
    EXPECT(!settings.suppresses_background_audio(false, false));
    EXPECT(settings.suppresses_background_audio(true, false));
    EXPECT(!settings.suppresses_background_audio(true, true));
}

TEST_CASE(tab_thumbnail_height_is_bounded_and_persisted)
{
    remove_settings_file();
    {
        auto settings = WebView::Settings::create(settings_path());
        auto tabs = settings.tab_settings();
        tabs.show_tab_thumbnails = true;
        tabs.unread_indicator_style = WebView::TabUnreadIndicatorStyle::Underline;
        tabs.tab_thumbnail_height = 46;
        settings.set_tab_settings(tabs);
        EXPECT(settings.tab_settings().show_tab_thumbnails);
        EXPECT_EQ(settings.tab_settings().unread_indicator_style, WebView::TabUnreadIndicatorStyle::Underline);
        EXPECT_EQ(settings.tab_settings().tab_thumbnail_height, 46);

        auto json = settings.serialize_json().as_object().get_object("tabs"sv).value();
        json.set("tabThumbnailHeight"sv, 96);
        auto parsed = WebView::Settings::parse_tab_settings(JsonValue { json }, settings.tab_settings());
        EXPECT_EQ(parsed.tab_thumbnail_height, 48);
        json.set("tabThumbnailHeight"sv, 12);
        parsed = WebView::Settings::parse_tab_settings(JsonValue { json }, settings.tab_settings());
        EXPECT_EQ(parsed.tab_thumbnail_height, 24);
    }
    {
        auto settings = WebView::Settings::create(settings_path());
        EXPECT(settings.tab_settings().show_tab_thumbnails);
        EXPECT_EQ(settings.tab_settings().tab_thumbnail_height, 46);
    }
}
