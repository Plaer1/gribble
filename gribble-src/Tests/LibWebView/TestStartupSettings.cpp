/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/LexicalPath.h>
#include <AK/StringBuilder.h>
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


TEST_CASE(theme_defaults_apply_once_and_preserve_custom_background_on_reload)
{
    remove_settings_file();
    write_settings_file(R"({"appearance":{"colorTheme":"harbor","newTabBackground":{"enabled":true,"pattern":"sparkles"}}})"sv);
    auto settings = WebView::Settings::create(settings_path());
    EXPECT_EQ(settings.appearance().color_theme, WebView::ColorTheme::OpenClank);
    VERIFY(settings.appearance().new_tab_background.has_value());
    EXPECT_EQ(settings.appearance().new_tab_background->pattern, "sparkles"sv);

    auto appearance = settings.appearance();
    appearance.color_theme = WebView::ColorTheme::Midnight;
    settings.set_appearance(appearance);
    appearance = settings.appearance();
    EXPECT_EQ(appearance.interface_theme, WebView::ThemePreference::Dark);
    EXPECT_EQ(appearance.new_tab_background->pattern, "rain"sv);
    EXPECT_EQ(appearance.new_tab_background->intensity, 0.5);
    appearance.new_tab_background->pattern = "petals"_string;
    settings.set_appearance(appearance);
    auto restored = WebView::Settings::create(settings_path());
    EXPECT_EQ(restored.appearance().color_theme, WebView::ColorTheme::Midnight);
    EXPECT_EQ(restored.appearance().new_tab_background->pattern, "petals"sv);

    appearance.color_theme = WebView::ColorTheme::Paper;
    restored.set_appearance(appearance);
    EXPECT_EQ(restored.appearance().interface_theme, WebView::ThemePreference::Light);
    EXPECT_EQ(restored.appearance().new_tab_background->pattern, "dots"sv);
    remove_settings_file();
}

TEST_CASE(open_clank_theme_and_bookmarks_bar_new_tab_preference_roundtrip)
{
    remove_settings_file();

    auto settings = WebView::Settings::create(settings_path());
    EXPECT(!settings.appearance().bookmarks_bar_only_on_new_tab);
    auto appearance = settings.appearance();
    appearance.color_theme = WebView::ColorTheme::OpenClank;
    appearance.bookmarks_bar_only_on_new_tab = true;
    settings.set_appearance(move(appearance));

    auto reloaded = WebView::Settings::create(settings_path());
    EXPECT_EQ(reloaded.appearance().color_theme, WebView::ColorTheme::OpenClank);
    EXPECT(reloaded.appearance().bookmarks_bar_only_on_new_tab);
    EXPECT_EQ(reloaded.appearance().show_bookmarks_bar, WebView::ShowBookmarksBar::Never);
    remove_settings_file();
}

TEST_CASE(new_tab_background_tuned_defaults_remain_disabled)
{
    WebView::NewTabBackground defaults;
    EXPECT(!defaults.enabled);
    EXPECT_EQ(defaults.pattern, "clanker-signal-weave"sv);
    EXPECT_EQ(defaults.intensity, 0.2);
    EXPECT_EQ(defaults.size, 1.8);
}

TEST_CASE(new_tab_background_is_optional_until_initialized_and_validates_supported_patterns)
{
    remove_settings_file();
    auto settings = WebView::Settings::create(settings_path());
    auto initial = settings.serialize_json();
    auto appearance_json = initial.as_object().get_object("appearance"sv);
    VERIFY(appearance_json.has_value());
    EXPECT(!appearance_json->has("newTabBackground"sv));

    auto appearance = settings.appearance();
    WebView::NewTabBackground background;
    background.base_color = "#F3EEDB"_string;
    background.enabled = true;
    background.pattern = "clanker-gem-drift"_string;
    background.color = "#23AFC4"_string;
    background.intensity = 0.72;
    background.size = 1.4;
    appearance.new_tab_background = background;
    settings.set_appearance(move(appearance));

    auto reloaded = WebView::Settings::create(settings_path());
    VERIFY(reloaded.appearance().new_tab_background.has_value());
    auto const& persisted = *reloaded.appearance().new_tab_background;
    EXPECT_EQ(persisted.base_color, "#f3eedb"sv);
    EXPECT(persisted.enabled);
    EXPECT_EQ(persisted.pattern, "clanker-gem-drift"sv);
    EXPECT_EQ(persisted.color, "#23afc4"sv);
    EXPECT_EQ(persisted.intensity, 0.72);
    EXPECT_EQ(persisted.size, 1.4);

    write_settings_file(R"({"appearance":{"newTabBackground":{"baseColor":"not-a-color","enabled":true,"pattern":"clanker-sweep","color":"#xyzxyz","intensity":4,"size":0.1}}})"sv);
    auto retired = WebView::Settings::create(settings_path());
    VERIFY(retired.appearance().new_tab_background.has_value());
    auto const& safe = *retired.appearance().new_tab_background;
    EXPECT_EQ(safe.base_color, ""sv);
    EXPECT(!safe.enabled);
    EXPECT_EQ(safe.pattern, "none"sv);
    EXPECT_EQ(safe.color, ""sv);
    EXPECT_EQ(safe.intensity, 0.2);
    EXPECT_EQ(safe.size, 1.8);
    remove_settings_file();
}

TEST_CASE(new_tab_background_controls_round_trip_per_pattern_and_preserve_off_step_values)
{
    remove_settings_file();
    auto settings = WebView::Settings::create(settings_path());
    auto appearance = settings.appearance();
    WebView::NewTabBackground background;
    background.pattern = "clanker-matrix-rain"_string;
    JsonObject signal_controls;
    signal_controls.set("snakePaintTrail"sv, true);
    signal_controls.set("snakeSpeed"sv, 232.5);
    signal_controls.set("snakeCount"sv, 900);
    signal_controls.set("signalActivity"sv, 75);
    signal_controls.set("pulseWeave"sv, 42);
    background.controls.set("clanker-signal-weave"sv, JsonValue { move(signal_controls) });
    JsonObject matrix_controls;
    matrix_controls.set("advancedSettings"sv, true);
    matrix_controls.set("splashColorVariance"sv, 0.32);
    background.controls.set("clanker-matrix-rain"sv, JsonValue { move(matrix_controls) });
    JsonObject gem_controls;
    gem_controls.set("driftSpeed"sv, 275.0);
    gem_controls.set("gemSizeVariation"sv, 69.0);
    gem_controls.set("gemSizeFloor"sv, 61.6666666667);
    gem_controls.set("gemSizeCeiling"sv, 138.3333333333);
    background.controls.set("clanker-gem-drift"sv, JsonValue { move(gem_controls) });
    JsonObject lcars_controls;
    lcars_controls.set("visualMode"sv, "status-sweep"_string);
    lcars_controls.set("statusSweepDirection"sv, 1);
    lcars_controls.set("scanSpeed"sv, 125.0);
    lcars_controls.set("speedGain"sv, 0.0);
    background.controls.set("clanker-lcars"sv, JsonValue { move(lcars_controls) });
    appearance.new_tab_background = background;
    settings.set_appearance(move(appearance));

    auto reloaded = WebView::Settings::create(settings_path());
    VERIFY(reloaded.appearance().new_tab_background.has_value());
    auto const& controls = reloaded.appearance().new_tab_background->controls;
    auto signal = controls.get_object("clanker-signal-weave"sv);
    VERIFY(signal.has_value());
    EXPECT_EQ(signal->get_bool("snakePaintTrail"sv).value_or(false), true);
    EXPECT_EQ(signal->get_double_with_precision_loss("snakeSpeed"sv).value_or(0), 232.5);
    EXPECT_EQ(signal->get_double_with_precision_loss("snakeCount"sv).value_or(0), 128.0);
    EXPECT_EQ(signal->get_double_with_precision_loss("signalActivity"sv).value_or(0), 75.0);
    EXPECT(!signal->has("pulseWeave"sv));
    auto matrix = controls.get_object("clanker-matrix-rain"sv);
    VERIFY(matrix.has_value());
    EXPECT_EQ(matrix->get_bool("advancedSettings"sv).value_or(false), true);
    EXPECT_EQ(matrix->get_double_with_precision_loss("splashColorVariance"sv).value_or(0), 0.32);
    auto lcars = controls.get_object("clanker-lcars"sv);
    VERIFY(lcars.has_value());
    EXPECT_EQ(lcars->get_string("visualMode"sv).value_or(String {}), "status-sweep"_string);
    EXPECT_EQ(lcars->get_string("statusSweepDirection"sv).value_or(String {}), "rtl"_string);
    EXPECT_EQ(lcars->get_double_with_precision_loss("scanSpeed"sv).value_or(-1), 125.0);
    EXPECT_EQ(lcars->get_double_with_precision_loss("speedGain"sv).value_or(-1), 0.0);
    auto gem = controls.get_object("clanker-gem-drift"sv);
    VERIFY(gem.has_value());
    EXPECT_EQ(gem->get_double_with_precision_loss("driftSpeed"sv).value_or(0), 275.0);
    EXPECT_EQ(gem->get_double_with_precision_loss("gemSizeVariation"sv).value_or(0), 69.0);
    EXPECT_EQ(gem->get_double_with_precision_loss("gemSizeFloor"sv).value_or(0), 61.6666666667);
    EXPECT_EQ(gem->get_double_with_precision_loss("gemSizeCeiling"sv).value_or(0), 138.3333333333);

    write_settings_file(R"({"appearance":{"newTabBackground":{"controls":{"clanker-emoji-drift":{"gemSizeVariation":69}}}}})"sv);
    auto legacy = WebView::Settings::create(settings_path());
    VERIFY(legacy.appearance().new_tab_background.has_value());
    auto legacy_controls = legacy.appearance().new_tab_background->controls.get_object("clanker-emoji-drift"sv);
    VERIFY(legacy_controls.has_value());
    EXPECT_EQ(legacy_controls->get_double_with_precision_loss("gemSizeVariation"sv).value_or(-1), 69.0);
    EXPECT(!legacy_controls->has("gemSizeFloor"sv));
    EXPECT(!legacy_controls->has("gemSizeCeiling"sv));

    write_settings_file(R"({"appearance":{"newTabBackground":{"controls":{"clanker-gem-drift":{"gemSizeVariation":100,"gemSizeFloor":900,"gemSizeCeiling":20,"gemSizeOther":3}}}}})"sv);
    auto ordered = WebView::Settings::create(settings_path());
    VERIFY(ordered.appearance().new_tab_background.has_value());
    auto ordered_controls = ordered.appearance().new_tab_background->controls.get_object("clanker-gem-drift"sv);
    VERIFY(ordered_controls.has_value());
    EXPECT_EQ(ordered_controls->get_double_with_precision_loss("gemSizeFloor"sv).value_or(-1), 20.0);
    EXPECT_EQ(ordered_controls->get_double_with_precision_loss("gemSizeCeiling"sv).value_or(-1), 20.0);
    EXPECT_EQ(ordered_controls->get_double_with_precision_loss("gemSizeVariation"sv).value_or(-1), 100.0);
    EXPECT(!ordered_controls->has("gemSizeOther"sv));
    remove_settings_file();
}

TEST_CASE(new_tab_background_controls_drop_unknown_and_invalid_values_and_clamp_numeric_values)
{
    remove_settings_file();
    write_settings_file(R"({"appearance":{"newTabBackground":{"pattern":"clanker-matrix-rain","controls":{"clanker-matrix-rain":{"advancedSettings":true,"splashColorVariance":0.32,"splashBounce":99,"splashRainDown":"yes","unknownControl":5},"clanker-lcars":{"lcarsMode":true},"not-a-pattern":{"enabled":true}}}}})"sv);

    auto settings = WebView::Settings::create(settings_path());
    VERIFY(settings.appearance().new_tab_background.has_value());
    auto const& controls = settings.appearance().new_tab_background->controls;
    auto matrix = controls.get_object("clanker-matrix-rain"sv);
    VERIFY(matrix.has_value());
    EXPECT_EQ(matrix->get_bool("advancedSettings"sv).value_or(false), true);
    EXPECT_EQ(matrix->get_double_with_precision_loss("splashColorVariance"sv).value_or(0), 0.32);
    // splashBounce was removed upstream along with splashGravity / splashCollisionForce /
    // splashRainBounceSides, so it must be dropped rather than clamped.
    EXPECT(!matrix->has("splashBounce"sv));
    EXPECT(!matrix->has("splashGravity"sv));
    EXPECT(!matrix->has("splashCollisionForce"sv));
    EXPECT(!matrix->has("splashRainBounceSides"sv));
    EXPECT(!matrix->has("splashRainDown"sv));
    EXPECT(!matrix->has("unknownControl"sv));
    EXPECT(!controls.has("clanker-lcars"sv));
    EXPECT(!controls.has("not-a-pattern"sv));
    remove_settings_file();
}

TEST_CASE(new_tab_background_controls_over_size_limit_are_dropped)
{
    remove_settings_file();
    write_settings_file(R"({"appearance":{"newTabBackground":{"controls":{"clanker-matrix-rain":{"advancedSettings":true,"splashColorVariance":0.32}}}}})"sv);
    // Inflate the parent background object beyond the shared 16 KiB config bound.
    auto file = MUST(Core::File::open(settings_path(), Core::File::OpenMode::Write | Core::File::OpenMode::Truncate));
    StringBuilder oversized;
    oversized.append(R"({"appearance":{"newTabBackground":{"controls":{"clanker-matrix-rain":{"advancedSettings":true,"splashColorVariance":0.32}},"padding":" )"sv);
    for (size_t i = 0; i < 17 * 1024; ++i)
        oversized.append('x');
    oversized.append(R"("}}})"sv);
    MUST(file->write_until_depleted(oversized.string_view().bytes()));

    auto settings = WebView::Settings::create(settings_path());
    VERIFY(settings.appearance().new_tab_background.has_value());
    EXPECT(settings.appearance().new_tab_background->controls.is_empty());
    remove_settings_file();
}

TEST_CASE(new_builtin_search_engine_catalog_has_stable_profile_independent_routes)
{
    auto expect_route = [](StringView id, StringView name, StringView url, StringView nickname) {
        auto engine = WebView::find_builtin_search_engine_by_id(id);
        VERIFY(engine.has_value());
        EXPECT_EQ(engine->name, name);
        EXPECT_EQ(engine->query_url, url);
        EXPECT_EQ(engine->nickname, nickname);
    };
    expect_route("builtin:youtube"sv, "YouTube"sv, "https://www.youtube.com/results?search_query=%s"sv, "yt"sv);
    expect_route("builtin:chatgpt"sv, "ChatGPT"sv, "https://chatgpt.com/?q=%s&hints=search"sv, "gpt"sv);
    expect_route("builtin:gemini"sv, "Gemini"sv, "https://gemini.google.com/app?q=%s"sv, "gemini"sv);
    expect_route("builtin:steam"sv, "Steam Store"sv, "https://store.steampowered.com/search/?term=%s"sv, "steam"sv);
    expect_route("builtin:wikipedia"sv, "Wikipedia"sv, "https://en.wikipedia.org/w/index.php?search=%s"sv, "wiki"sv);
}

TEST_CASE(builtin_search_engines_are_editable_by_stable_id_and_resolve_fresh_urls)
{
    remove_settings_file();
    auto settings = WebView::Settings::create(settings_path());
    auto youtube = settings.find_search_engine_by_id("builtin:youtube"sv);
    VERIFY(youtube.has_value());
    youtube->name = "Video Search"_string;
    youtube->nickname = "video"_string;
    youtube->query_url = "https://www.youtube.com/results?search_query=%s&source=profile"_string;
    EXPECT(!settings.update_builtin_search_engine(youtube.release_value()).is_error());

    auto resolved = settings.resolve_search_query(WebView::IsPrivate::No, "@video cats and dogs"sv);
    VERIFY(resolved.has_value());
    EXPECT_EQ(resolved->engine.id, "builtin:youtube"sv);
    EXPECT_EQ(resolved->engine.format_search_query_for_navigation(resolved->query), "https://www.youtube.com/results?search_query=cats%20and%20dogs&source=profile"sv);
    auto immutable_default = WebView::find_builtin_search_engine_by_id("builtin:youtube"sv);
    VERIFY(immutable_default.has_value());
    EXPECT_EQ(immutable_default->name, "YouTube"sv);

    auto reloaded = WebView::Settings::create(settings_path());
    auto persisted = reloaded.find_search_engine_by_id("builtin:youtube"sv);
    VERIFY(persisted.has_value());
    EXPECT_EQ(persisted->name, "Video Search"sv);
    EXPECT_EQ(persisted->query_url, "https://www.youtube.com/results?search_query=%s&source=profile"sv);
    remove_settings_file();
}

TEST_CASE(disabled_builtins_are_not_resolved_and_default_falls_back_without_implicit_none)
{
    remove_settings_file();
    auto settings = WebView::Settings::create(settings_path());
    auto google = settings.find_search_engine_by_id("builtin:google"sv);
    VERIFY(google.has_value());
    auto selection = settings.search_engine_settings();
    selection.engine = google;
    selection.keep_last_selected_engine = false;
    settings.set_search_engine_settings(move(selection));
    google->nickname = "offline-google"_string;
    google->enabled = false;
    EXPECT(!settings.update_builtin_search_engine(google.release_value()).is_error());

    auto disabled_nickname = settings.resolve_search_query(WebView::IsPrivate::No, "@offline-google cats"sv);
    EXPECT(!disabled_nickname.has_value());
    auto unknown_nickname = settings.resolve_search_query(WebView::IsPrivate::No, "@not-a-provider cats"sv);
    VERIFY(unknown_nickname.has_value());
    EXPECT_EQ(unknown_nickname->engine.id, "builtin:brave"sv);
    auto fallback = settings.search_engine_for(WebView::IsPrivate::No);
    VERIFY(fallback.has_value());
    EXPECT_EQ(fallback->id, "builtin:brave"sv);

    WebView::SearchEngineSettings no_engine;
    no_engine.engine.clear();
    no_engine.keep_last_selected_engine = false;
    settings.set_search_engine_settings(move(no_engine));
    EXPECT(!settings.resolve_search_query(WebView::IsPrivate::No, "plain words"sv).has_value());

    remove_settings_file();
}

TEST_CASE(custom_search_engine_enabled_state_survives_add_edit_reload_and_fallback)
{
    remove_settings_file();
    auto settings = WebView::Settings::create(settings_path());
    WebView::SearchEngine custom {
        .name = "Manual Provider"_string,
        .query_url = "https://manual.example.test/?q=%s"_string,
        .id = "custom:manual-provider"_string,
        .nickname = "manual"_string,
        .image_search = WebView::ImageSearchTemplate {
            .action_url = "https://manual.example.test/images?image={{imageUrl}}"_string,
        },
        .enabled = false,
    };
    EXPECT(!settings.add_custom_search_engine(custom).is_error());
    auto disabled = settings.find_search_engine_by_id("custom:manual-provider"sv);
    VERIFY(disabled.has_value());
    EXPECT(!disabled->enabled);
    EXPECT(!settings.resolve_search_query(WebView::IsPrivate::No, "@manual cats"sv).has_value());

    auto reloaded_disabled = WebView::Settings::create(settings_path());
    auto persisted_disabled = reloaded_disabled.find_search_engine_by_id("custom:manual-provider"sv);
    VERIFY(persisted_disabled.has_value());
    EXPECT(!persisted_disabled->enabled);
    EXPECT(!reloaded_disabled.resolve_search_query(WebView::IsPrivate::No, "@manual cats"sv).has_value());

    persisted_disabled->enabled = true;
    EXPECT(!reloaded_disabled.update_custom_search_engine(*persisted_disabled).is_error());
    auto enabled = reloaded_disabled.find_search_engine_by_id("custom:manual-provider"sv);
    VERIFY(enabled.has_value());
    EXPECT(enabled->enabled);
    auto selection = reloaded_disabled.search_engine_settings();
    selection.engine = enabled;
    selection.keep_last_selected_engine = true;
    reloaded_disabled.set_search_engine_settings(move(selection));
    selection = reloaded_disabled.search_engine_settings();
    selection.private_engine_id = "custom:manual-provider"_string;
    selection.image_engine_id = "custom:manual-provider"_string;
    selection.last_selected_engine_id = "custom:manual-provider"_string;
    reloaded_disabled.set_search_engine_settings(move(selection));
    EXPECT(reloaded_disabled.image_search_engine().has_value());

    enabled = reloaded_disabled.find_search_engine_by_id("custom:manual-provider"sv);
    VERIFY(enabled.has_value());
    enabled->enabled = false;
    EXPECT(!reloaded_disabled.update_custom_search_engine(*enabled).is_error());
    auto fallback = reloaded_disabled.search_engine_settings().engine;
    VERIFY(fallback.has_value());
    EXPECT_EQ(fallback->id, "builtin:google"sv);
    EXPECT(!reloaded_disabled.search_engine_settings().private_engine_id.has_value());
    EXPECT(!reloaded_disabled.search_engine_settings().image_engine_id.has_value());
    EXPECT(!reloaded_disabled.search_engine_settings().last_selected_engine_id.has_value());
    EXPECT(!reloaded_disabled.image_search_engine().has_value());
    EXPECT(!reloaded_disabled.resolve_search_query(WebView::IsPrivate::No, "@manual cats"sv).has_value());
    auto reloaded_again = WebView::Settings::create(settings_path());
    auto disabled_again = reloaded_again.find_search_engine_by_id("custom:manual-provider"sv);
    VERIFY(disabled_again.has_value());
    EXPECT(!disabled_again->enabled);
    EXPECT_EQ(reloaded_again.search_engine_settings().engine->id, "builtin:google"sv);

    disabled_again->enabled = true;
    EXPECT(!reloaded_again.update_custom_search_engine(*disabled_again).is_error());
    auto resolved = reloaded_again.resolve_search_query(WebView::IsPrivate::No, "@manual cats"sv);
    VERIFY(resolved.has_value());
    EXPECT_EQ(resolved->engine.id, "custom:manual-provider"sv);
    EXPECT_EQ(resolved->engine.format_search_query_for_navigation(resolved->query), "https://manual.example.test/?q=cats"sv);
    remove_settings_file();
}

TEST_CASE(all_disabled_builtins_and_explicit_none_never_issue_a_search)
{
    remove_settings_file();
    auto settings = WebView::Settings::create(settings_path());
    auto engines = settings.available_search_engines();
    for (auto const& engine : engines) {
        if (!engine.id.starts_with_bytes("builtin:"sv))
            continue;
        EXPECT(!settings.set_builtin_search_engine_enabled(engine.id, false).is_error());
    }
    WebView::SearchEngineSettings no_engine;
    no_engine.engine.clear();
    no_engine.keep_last_selected_engine = false;
    settings.set_search_engine_settings(move(no_engine));
    EXPECT(!settings.search_engine_for(WebView::IsPrivate::No).has_value());
    EXPECT(!settings.resolve_search_query(WebView::IsPrivate::No, "no remote search"sv).has_value());
    auto reloaded = WebView::Settings::create(settings_path());
    EXPECT(!reloaded.search_engine_for(WebView::IsPrivate::No).has_value());
    EXPECT(!reloaded.resolve_search_query(WebView::IsPrivate::No, "no remote search"sv).has_value());
    remove_settings_file();
}

TEST_CASE(disabled_builtin_cannot_remain_the_image_search_engine)
{
    remove_settings_file();
    auto settings = WebView::Settings::create(settings_path());
    auto google = settings.find_search_engine_by_id("builtin:google"sv);
    VERIFY(google.has_value());
    google->image_search = WebView::ImageSearchTemplate {
        .action_url = "https://images.example.test/search?image={{imageUrl}}"_string,
    };
    EXPECT(!settings.update_builtin_search_engine(google.release_value()).is_error());
    auto selection = settings.search_engine_settings();
    selection.image_engine_id = "builtin:google"_string;
    settings.set_search_engine_settings(move(selection));
    EXPECT(settings.image_search_engine().has_value());
    EXPECT(!settings.set_builtin_search_engine_enabled("builtin:google"sv, false).is_error());
    EXPECT(!settings.image_search_engine().has_value());
    remove_settings_file();
}

TEST_CASE(appearance_roundness_is_bounded_and_roundtrips)
{
    remove_settings_file();
    write_settings_file(R"({"appearance":{"chromeRoundness":83}})"sv);
    auto settings = WebView::Settings::create(settings_path());
    EXPECT_EQ(settings.appearance().chrome_roundness, 83);
    EXPECT(settings.appearance().specify_edge_hardness);
    EXPECT_EQ(settings.appearance().effective_chrome_roundness(), 83);
    EXPECT(!settings.appearance().mac_window_control_style.has_value());
    EXPECT(!settings.appearance().mac_window_controls_on_left.has_value());

    auto appearance = settings.appearance();
    appearance.chrome_roundness = 36;
    settings.set_appearance(appearance);
    auto reloaded = WebView::Settings::create(settings_path());
    EXPECT_EQ(reloaded.appearance().chrome_roundness, 36);

    appearance = reloaded.appearance();
    appearance.chrome_roundness = 0;
    reloaded.set_appearance(appearance);
    EXPECT_EQ(WebView::Settings::create(settings_path()).appearance().chrome_roundness, 0);
    appearance.specify_edge_hardness = false;
    appearance.mac_window_control_style = true;
    appearance.mac_window_controls_on_left = false;
    reloaded.set_appearance(appearance);
    auto disabled = WebView::Settings::create(settings_path()).appearance();
    EXPECT_EQ(disabled.chrome_roundness, 0);
    EXPECT_EQ(disabled.effective_chrome_roundness(), WebView::Appearance::default_chrome_roundness);
    EXPECT(!disabled.specify_edge_hardness);
    EXPECT(disabled.mac_window_control_style.value_or(false));
    EXPECT(!disabled.mac_window_controls_on_left.value_or(true));
    appearance.specify_edge_hardness = true;
    appearance.mac_window_control_style.clear();
    appearance.mac_window_controls_on_left.clear();
    reloaded.set_appearance(appearance);
    auto enabled = WebView::Settings::create(settings_path()).appearance();
    EXPECT_EQ(enabled.effective_chrome_roundness(), 0);
    EXPECT(!enabled.mac_window_control_style.has_value());
    EXPECT(!enabled.mac_window_controls_on_left.has_value());
    appearance.chrome_roundness = 100;
    reloaded.set_appearance(appearance);
    EXPECT_EQ(WebView::Settings::create(settings_path()).appearance().chrome_roundness, 100);

    write_settings_file(R"({"appearance":{"chromeRoundness":101}})"sv);
    auto invalid = WebView::Settings::create(settings_path());
    EXPECT_EQ(invalid.appearance().chrome_roundness, 50);
    EXPECT(!invalid.appearance().specify_edge_hardness);
    remove_settings_file();
}

TEST_CASE(appearance_chrome_motion_flags_default_false_validate_and_roundtrip)
{
    remove_settings_file();
    auto defaults = WebView::Settings::create(settings_path());
    EXPECT(!defaults.appearance().low_motion);
    EXPECT(!defaults.appearance().brand_band_below_tabs);
    EXPECT(!defaults.appearance().show_status_bar);

    auto appearance = defaults.appearance();
    appearance.low_motion = true;
    appearance.brand_band_below_tabs = true;
    appearance.show_status_bar = true;
    defaults.set_appearance(appearance);
    auto reloaded = WebView::Settings::create(settings_path());
    EXPECT(reloaded.appearance().low_motion);
    EXPECT(reloaded.appearance().brand_band_below_tabs);
    EXPECT(reloaded.appearance().show_status_bar);

    write_settings_file(R"({"appearance":{"lowMotion":"true","brandBandBelowTabs":1,"showStatusBar":"yes","chromeRoundness":101}})"sv);
    auto malformed = WebView::Settings::create(settings_path());
    EXPECT(!malformed.appearance().low_motion);
    EXPECT(!malformed.appearance().brand_band_below_tabs);
    EXPECT(!malformed.appearance().show_status_bar);
    EXPECT_EQ(malformed.appearance().chrome_roundness, 50);
    remove_settings_file();
}

TEST_CASE(open_clank_reduced_emojis_default_transition_and_manual_preference)
{
    remove_settings_file();
    auto defaults = WebView::Settings::create(settings_path());
    EXPECT(defaults.appearance().reduced_emojis);

    // Loading an already selected Open Clank theme does not apply the entry transition.
    write_settings_file(R"({"appearance":{"colorTheme":"open-clank"}})"sv);
    auto existing_theme = WebView::Settings::create(settings_path());
    EXPECT_EQ(existing_theme.appearance().color_theme, WebView::ColorTheme::OpenClank);
    EXPECT(existing_theme.appearance().reduced_emojis);

    // Entering Open Clank from another theme initializes the option to its un-reduced state once.
    remove_settings_file();
    auto settings = WebView::Settings::create(settings_path());
    auto appearance = settings.appearance();
    // Open Clank is the default theme, so leaving it first is what makes the next change an entry.
    appearance.color_theme = WebView::ColorTheme::Ocean;
    settings.set_appearance(appearance);
    appearance.color_theme = WebView::ColorTheme::OpenClank;
    settings.set_appearance(appearance);
    auto entered_theme = WebView::Settings::create(settings_path());
    EXPECT(!entered_theme.appearance().reduced_emojis);

    // A manual choice survives unrelated saves and settings reload.
    appearance = entered_theme.appearance();
    appearance.reduced_emojis = true;
    entered_theme.set_appearance(appearance);
    auto manually_enabled = WebView::Settings::create(settings_path());
    EXPECT(manually_enabled.appearance().reduced_emojis);
    appearance = manually_enabled.appearance();
    appearance.chrome_roundness = 73;
    manually_enabled.set_appearance(appearance);
    auto after_unrelated_edit = WebView::Settings::create(settings_path());
    EXPECT(after_unrelated_edit.appearance().reduced_emojis);
    EXPECT_EQ(after_unrelated_edit.appearance().chrome_roundness, 73);

    // Leaving and later re-entering applies the one-time entry default again.
    appearance = after_unrelated_edit.appearance();
    appearance.color_theme = WebView::ColorTheme::Ocean;
    after_unrelated_edit.set_appearance(appearance);
    auto ocean = WebView::Settings::create(settings_path());
    EXPECT(ocean.appearance().reduced_emojis);
    appearance = ocean.appearance();
    appearance.color_theme = WebView::ColorTheme::OpenClank;
    ocean.set_appearance(appearance);
    EXPECT(!WebView::Settings::create(settings_path()).appearance().reduced_emojis);
    remove_settings_file();
}

TEST_CASE(removed_builtin_search_engine_stays_removed_until_search_settings_reset)
{
    remove_settings_file();
    auto settings = WebView::Settings::create(settings_path());
    auto selected_engine = settings.find_search_engine_by_id("builtin:youtube"sv);
    VERIFY(selected_engine.has_value());
    auto selection = settings.search_engine_settings();
    selection.engine = selected_engine;
    settings.set_search_engine_settings(move(selection));
    VERIFY(settings.search_engine_settings().engine.has_value());
    auto default_id = settings.search_engine_settings().engine->id;
    EXPECT_EQ(default_id, "builtin:youtube"sv);
    EXPECT(!settings.remove_builtin_search_engine(default_id).is_error());
    auto fallback = settings.search_engine_settings().engine;
    VERIFY(fallback.has_value());
    EXPECT_EQ(fallback->id, "builtin:google"sv);
    EXPECT(!settings.find_search_engine_by_id(default_id).has_value());
    auto available = settings.available_search_engines();
    EXPECT(!any_of(available, [&](auto const& engine) { return engine.id == default_id; }));

    auto disabled_id = "builtin:brave"sv;
    EXPECT(!settings.set_builtin_search_engine_enabled(disabled_id, false).is_error());
    auto disabled = settings.find_search_engine_by_id(disabled_id);
    VERIFY(disabled.has_value());
    EXPECT(!disabled->enabled);

    auto reloaded = WebView::Settings::create(settings_path());
    EXPECT(!reloaded.find_search_engine_by_id(default_id).has_value());
    auto reloaded_selection = reloaded.search_engine_settings().engine;
    VERIFY(reloaded_selection.has_value());
    EXPECT_EQ(reloaded_selection->id, "builtin:google"sv);
    auto still_disabled = reloaded.find_search_engine_by_id(disabled_id);
    VERIFY(still_disabled.has_value());
    EXPECT(!still_disabled->enabled);

    reloaded.reset_search_engines();
    auto restored = WebView::Settings::create(settings_path());
    EXPECT(restored.find_search_engine_by_id(default_id).has_value());
    remove_settings_file();
}

TEST_CASE(custom_search_engine_builtin_name_collision_migrates_builtin_without_losing_custom_selection)
{
    remove_settings_file();
    write_settings_file(R"({"searchEngine":{"custom":[{"id":"custom:legacy-youtube","name":"YouTube","url":"https://legacy.example.test/?q=%s","nickname":"yt"}],"engine":"YouTube"}})"sv);

    auto settings = WebView::Settings::create(settings_path());
    auto custom = settings.find_search_engine_by_id("custom:legacy-youtube"sv);
    VERIFY(custom.has_value());
    EXPECT_EQ(custom->name, "YouTube"sv);
    EXPECT_EQ(custom->nickname, "yt"sv);
    EXPECT_EQ(custom->query_url, "https://legacy.example.test/?q=%s"sv);
    VERIFY(settings.search_engine_settings().engine.has_value());
    EXPECT_EQ(settings.search_engine_settings().engine->id, "custom:legacy-youtube"sv);

    auto resolved = settings.resolve_search_query(WebView::IsPrivate::No, "@yt cats"sv);
    VERIFY(resolved.has_value());
    EXPECT_EQ(resolved->engine.id, "custom:legacy-youtube"sv);
    EXPECT_EQ(resolved->engine.format_search_query_for_navigation(resolved->query), "https://legacy.example.test/?q=cats"sv);

    // Persist and reload to prove migration changes only the per-profile builtin view.
    EXPECT(!settings.update_custom_search_engine(*custom).is_error());
    auto reloaded = WebView::Settings::create(settings_path());
    auto persisted_custom = reloaded.find_search_engine_by_id("custom:legacy-youtube"sv);
    auto migrated_builtin = reloaded.find_search_engine_by_id("builtin:youtube"sv);
    VERIFY(persisted_custom.has_value());
    VERIFY(migrated_builtin.has_value());
    EXPECT_EQ(persisted_custom->name, "YouTube"sv);
    EXPECT_EQ(persisted_custom->nickname, "yt"sv);
    EXPECT_EQ(persisted_custom->query_url, "https://legacy.example.test/?q=%s"sv);
    EXPECT_EQ(migrated_builtin->name, "YouTube (built-in)"sv);
    auto static_youtube = WebView::find_builtin_search_engine_by_id("builtin:youtube"sv);
    VERIFY(static_youtube.has_value());
    EXPECT_EQ(static_youtube->name, "YouTube"sv);
    EXPECT_EQ(reloaded.search_engine_settings().engine->id, "custom:legacy-youtube"sv);
    remove_settings_file();
}

TEST_CASE(new_search_providers_keep_existing_custom_shortcuts)
{
    remove_settings_file();
    write_settings_file(R"({"searchEngine":{"custom":[{"id":"custom:spotify","name":"Spotify","url":"https://legacy.example.test/?q=%s","nickname":"spotify"},{"id":"custom:twitter","name":"Twitter","url":"https://legacy.example.test/?q=%s","nickname":"twitter"},{"id":"custom:youtube-music","name":"YouTube Music","url":"https://legacy.example.test/?q=%s","nickname":"ytm"},{"id":"custom:google-images","name":"Google Images","url":"https://legacy.example.test/?q=%s","nickname":"images"}],"defaultEngineId":"custom:spotify"}})"sv);
    auto settings = WebView::Settings::create(settings_path());
    for (auto nickname : { "spotify"sv, "twitter"sv, "ytm"sv, "images"sv }) {
        auto resolved = settings.resolve_search_query(WebView::IsPrivate::No, MUST(String::formatted("@{} cats", nickname)));
        VERIFY(resolved.has_value());
        EXPECT_EQ(resolved->engine.nickname, nickname);
        EXPECT_EQ(resolved->engine.query_url, "https://legacy.example.test/?q=%s"sv);
    }
    EXPECT_EQ(settings.search_engine_settings().engine->id, "custom:spotify"sv);
    remove_settings_file();
}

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
    write_settings_file(R"({"searchEngine":{"custom":[{"id":"custom:backup","name":"Backup Search","url":"https://backup.example.test/?q=%s","nickname":"backup"}],"builtinOverrides":[{"id":"builtin:google","name":"Google Profile Edit","url":"https://google.example.test/?q=%s","nickname":"gprofile","enabled":false}],"defaultEngineId":"custom:backup"}})"sv);
    auto settings = WebView::Settings::create(settings_path());
    VERIFY(settings.find_search_engine_by_id("custom:backup"sv).has_value());
    EXPECT_EQ(settings.find_search_engine_by_id("builtin:google"sv)->name, "Google Profile Edit"sv);

    auto backup_path = settings.reset_search_engines_with_profile_backup();
    VERIFY(!backup_path.is_error());
    EXPECT(FileSystem::exists(backup_path.value()));
    EXPECT(!settings.find_search_engine_by_id("custom:backup"sv).has_value());
    EXPECT_EQ(settings.find_search_engine_by_id("builtin:google"sv)->name, "Google"sv);
    auto backup = MUST(Core::File::open(backup_path.value(), Core::File::OpenMode::Read));
    auto contents = ByteString::copy(MUST(backup->read_until_eof()));
    EXPECT(contents.contains("custom:backup"sv));
    EXPECT(contents.contains("builtin:google"sv));
    EXPECT(contents.contains("Google Profile Edit"sv));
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

TEST_CASE(new_profiles_restore_the_last_session_by_default)
{
    remove_settings_file();

    auto settings = WebView::Settings::create(settings_path());
    EXPECT(settings.restore_previous_session());
    EXPECT_EQ(settings.startup_settings().mode, WebView::StartupMode::LastSession);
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

TEST_CASE(a_non_boolean_legacy_startup_value_uses_the_last_session_default)
{
    remove_settings_file();
    write_settings_file(R"({"restorePreviousSession":"yes"})"sv);

    auto settings = WebView::Settings::create(settings_path());
    EXPECT(settings.restore_previous_session());
    EXPECT_EQ(settings.startup_settings().mode, WebView::StartupMode::LastSession);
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

TEST_CASE(hibernation_site_exclusion_persists_through_an_in_memory_settings_mirror)
{
    struct Observer final : WebView::SettingsObserver {
        explicit Observer(WebView::Settings& settings)
            : SettingsObserver(settings)
        {
        }
        void tab_settings_changed() override { ++change_count; }
        size_t change_count { 0 };
    };

    auto settings = WebView::Settings::create(ByteString {});
    Observer observer(settings);
    auto site = parse_settings_url("https://mirror.example.test/path"sv);
    size_t persist_count = 0;
    bool persisted_site = false;
    settings.on_persist = [&] {
        auto candidate = settings.serialize_json();
        ++persist_count;
        auto tabs = candidate.as_object().get_object("tabs"sv);
        VERIFY(tabs.has_value());
        auto sites = tabs->get_array("hibernationSiteExclusions"sv);
        VERIFY(sites.has_value());
        persisted_site = false;
        for (auto const& item : sites->values()) {
            if (item.as_string() == "mirror.example.test"sv)
                persisted_site = true;
        }
    };

    MUST(settings.set_hibernation_site_excluded(site, true));
    EXPECT(settings.is_hibernation_site_excluded(site));
    EXPECT_EQ(persist_count, 1u);
    EXPECT_EQ(observer.change_count, 1u);
    EXPECT(persisted_site);

    MUST(settings.set_hibernation_site_excluded(site, false));
    EXPECT(!settings.is_hibernation_site_excluded(site));
    EXPECT_EQ(persist_count, 2u);
    EXPECT_EQ(observer.change_count, 2u);
    EXPECT(!persisted_site);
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

TEST_CASE(upstream_vertical_tab_position_migrates_without_gribble_position)
{
    auto settings = WebView::Settings::create_from_json(R"({"tabs":{"verticalTabsEnabled":true,"verticalTabsPosition":"right"}})"sv);
    EXPECT(settings.tab_settings().vertical_tabs_enabled);
    EXPECT_EQ(settings.tab_settings().vertical_tabs_position, WebView::VerticalTabsPosition::Right);
    EXPECT_EQ(settings.tab_settings().tab_bar_position, WebView::TabBarPosition::Right);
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
    input.set("confirmCloseTabs"sv, false);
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
    EXPECT(!parsed.confirm_close_tabs);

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
    EXPECT(!reloaded.tab_settings().confirm_close_tabs);
    remove_settings_file();
}

TEST_CASE(background_tab_loading_and_album_cover_settings)
{
    auto defaults = WebView::Settings::parse_tab_settings(JsonValue { JsonObject {} });
    EXPECT_EQ(defaults.tab_load_policy, WebView::TabLoadPolicy::OnOpen);
    EXPECT_EQ(defaults.tab_load_threshold, 10);

    JsonObject input;
    input.set("tabLoadPolicy"sv, "on-focus"sv);
    input.set("tabLoadThreshold"sv, 1);
    auto parsed = WebView::Settings::parse_tab_settings(JsonValue { input });
    EXPECT_EQ(parsed.tab_load_policy, WebView::TabLoadPolicy::OnFocus);
    EXPECT_EQ(parsed.tab_load_threshold, 1);

    input.set("tabLoadPolicy"sv, "after-threshold"sv);
    input.set("tabLoadThreshold"sv, 65535);
    input.set("cyclerPresentation"sv, "album-cover"sv);
    parsed = WebView::Settings::parse_tab_settings(JsonValue { input });
    remove_settings_file();
    {
        auto settings = WebView::Settings::create(settings_path());
        settings.set_tab_settings(parsed);
    }
    auto reloaded = WebView::Settings::create(settings_path());
    EXPECT_EQ(reloaded.tab_settings().tab_load_policy, WebView::TabLoadPolicy::AfterThreshold);
    EXPECT_EQ(reloaded.tab_settings().tab_load_threshold, 65535);
    EXPECT_EQ(reloaded.tab_settings().cycler_presentation, WebView::TabCyclerPresentation::AlbumCover);
    remove_settings_file();

    input.set("tabLoadPolicy"sv, "invalid"sv);
    input.set("tabLoadThreshold"sv, 0);
    auto invalid = WebView::Settings::parse_tab_settings(JsonValue { input }, parsed);
    EXPECT_EQ(invalid.tab_load_policy, WebView::TabLoadPolicy::AfterThreshold);
    EXPECT_EQ(invalid.tab_load_threshold, 65535);
    input.set("tabLoadThreshold"sv, 65536);
    invalid = WebView::Settings::parse_tab_settings(JsonValue { input });
    EXPECT_EQ(invalid.tab_load_threshold, 10);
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

TEST_CASE(horizontal_tab_layout_settings_are_bounded_and_persisted)
{
    JsonObject input;
    input.set("maximumTabWidth"sv, 240);
    input.set("horizontalTabAlignment"sv, "right"sv);
    auto parsed = WebView::Settings::parse_tab_settings(JsonValue { input });
    EXPECT(!parsed.limit_tab_width);
    EXPECT(!parsed.reserve_tab_close_space);
    EXPECT(!parsed.hide_pinned_tab_titles);
    EXPECT_EQ(parsed.maximum_tab_width, 240);
    EXPECT_EQ(parsed.horizontal_tab_alignment, WebView::HorizontalTabAlignment::Right);

    input.set("limitTabWidth"sv, true);
    input.set("reserveTabCloseSpace"sv, true);
    input.set("hidePinnedTabTitles"sv, true);
    parsed = WebView::Settings::parse_tab_settings(JsonValue { input });
    EXPECT(parsed.limit_tab_width);
    EXPECT(parsed.reserve_tab_close_space);

    remove_settings_file();
    {
        auto settings = WebView::Settings::create(settings_path());
        settings.set_tab_settings(parsed);
    }
    auto reloaded = WebView::Settings::create(settings_path());
    EXPECT(reloaded.tab_settings().limit_tab_width);
    EXPECT(reloaded.tab_settings().reserve_tab_close_space);
    EXPECT(reloaded.tab_settings().hide_pinned_tab_titles);
    EXPECT_EQ(reloaded.tab_settings().maximum_tab_width, 240);
    EXPECT_EQ(reloaded.tab_settings().horizontal_tab_alignment, WebView::HorizontalTabAlignment::Right);
    remove_settings_file();

    input.set("maximumTabWidth"sv, 2000);
    input.set("horizontalTabAlignment"sv, "invalid"sv);
    parsed = WebView::Settings::parse_tab_settings(JsonValue { input });
    EXPECT_EQ(parsed.maximum_tab_width, 1200);
    EXPECT_EQ(parsed.horizontal_tab_alignment, WebView::HorizontalTabAlignment::Left);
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

TEST_CASE(element_picker_repeats_undo_only_the_matching_style_and_site_reset_persists)
{
    remove_settings_file();
    auto host = "pick.example"_string;
    auto other = "other.example"_string;
    auto card = "#card"_string;
    auto sidebar = "#sidebar"_string;
    {
        auto settings = WebView::Settings::create(settings_path());
        settings.set_force_dark_for_host(host, true);
        settings.toggle_site_element_style(other, 3, card);
        settings.toggle_site_element_style(host, 2, card);
        settings.toggle_site_element_style(host, 3, card);
        settings.toggle_site_element_style(host, 3, sidebar);
        EXPECT(settings.site_element_styles_css(host).contains(":is(#card)"sv));
    }
    {
        auto settings = WebView::Settings::create(settings_path());
        settings.toggle_site_element_style(host, 3, card);
        auto css = settings.site_element_styles_css(host);
        EXPECT(!css.contains(":is(#card)"sv));
        EXPECT(css.contains("#card { background:"sv));
        EXPECT(css.contains(":is(#sidebar)"sv));
        settings.toggle_site_element_style(host, 2, card);
        EXPECT(!settings.content_settings().element_background_selectors_per_host.contains(host));
        settings.toggle_site_element_style(host, 3, sidebar);
        EXPECT(settings.site_element_styles_css(host).is_empty());
    }
    {
        auto settings = WebView::Settings::create(settings_path());
        EXPECT(settings.site_element_styles_css(host).is_empty());
        settings.toggle_site_element_style(host, 2, sidebar);
        settings.toggle_site_element_style(host, 3, card);
        settings.reset_site_element_styles(host);
        EXPECT(settings.site_element_styles_css(host).is_empty());
    }
    auto reloaded = WebView::Settings::create(settings_path());
    EXPECT(reloaded.site_element_styles_css(host).is_empty());
    EXPECT(reloaded.site_element_styles_css(other).contains(":is(#card)"sv));
    EXPECT(reloaded.content_settings().force_dark_per_host.contains(host));
    remove_settings_file();
}
