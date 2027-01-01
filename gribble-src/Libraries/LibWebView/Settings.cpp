/*
 * Copyright (c) 2025-2026, Tim Flynn <trflynn89@ladybird.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibWebCommon/WebView/ColorTheme.h>
#include <AK/ByteString.h>
#include <AK/CharacterTypes.h>
#include <cmath>
#include <AK/Hex.h>
#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/JsonValue.h>
#include <AK/LexicalPath.h>
#include <AK/NumericLimits.h>
#include <AK/Random.h>
#include <AK/ScopeGuard.h>
#include <AK/StringBuilder.h>
#include <AK/Utf16String.h>
#include <LibCore/Directory.h>
#include <LibCore/File.h>
#include <LibCore/GeolocationProvider.h>
#include <LibCore/Resource.h>
#include <LibCore/StandardPaths.h>
#include <LibCore/System.h>
#include <LibCrypto/Hash/Hash.h>
#include <LibFileSystem/FileSystem.h>
#include <LibURL/InternalURLs.h>
#include <LibURL/Parser.h>
#include <LibUnicode/IDNA.h>
#include <LibUnicode/Locale.h>
#include <LibWebCommon/Loader/ContentBlocking.h>
#include <LibWebCommon/Appearance/PageAppearance.h>
#include <LibWebCommon/Loader/DynamicContentBlockingRules.h>
#include <LibWebCommon/Loader/UserAgent.h>
#include <LibWebView/Application.h>
#include <LibWebView/BrowsingSession.h>
#include <LibWebView/ContentBlockingCatalog.h>
#include <LibWebView/Settings.h>
#include <LibWebView/StringFFI.h>
#include <LibWebView/Utilities.h>

namespace WebView {

static constexpr auto FIRST_RUN_COMPLETE_KEY = "firstRunComplete"sv;
static constexpr auto NEW_TAB_PAGE_URL_KEY = "newTabPageURL"sv;
static constexpr auto RESTORE_PREVIOUS_SESSION_KEY = "restorePreviousSession"sv;

static constexpr auto LANGUAGES_KEY = "languages"sv;
static constexpr auto TRANSLATION_PREFERS_HIGHER_QUALITY_KEY = "translationPrefersHigherQuality"sv;

static constexpr auto APPEARANCE_KEY = "appearance"sv;
static constexpr auto SHOW_ALL_TABS_BUTTON_KEY = "showAllTabsButton"sv;
static constexpr auto SHOW_SIDEBAR_BUTTON_KEY = "showSidebarButton"sv;
static constexpr auto SHOW_HOME_BUTTON_KEY = "showHomeButton"sv;
static constexpr auto SHOW_MENU_BAR_KEY = "showMenuBar"sv;
static constexpr auto ALWAYS_SHOW_SCROLLBARS_KEY = "alwaysShowScrollbars"sv;
static constexpr auto VIDEO_UPSCALING_KEY = "videoUpscaling"sv;
static constexpr auto CANVAS_UPSCALING_KEY = "canvasUpscaling"sv;

static constexpr auto FSR_VIDEO_UPSCALING_KEY = "fsrVideoUpscaling"sv;
static constexpr auto FSR_CANVAS_UPSCALING_KEY = "fsrCanvasUpscaling"sv;
static constexpr auto SHOW_BOOKMARKS_BAR_KEY = "showBookmarksBar"sv;
static constexpr auto BOOKMARKS_BAR_ONLY_ON_NEW_TAB_KEY = "bookmarksBarOnlyOnNewTab"sv;
static constexpr auto INTERFACE_THEME_KEY = "interfaceTheme"sv;
static constexpr auto WEBSITE_COLOR_SCHEME_KEY = "websiteColorScheme"sv;
static constexpr auto COLOR_THEME_KEY = "colorTheme"sv;
static constexpr auto REDUCED_EMOJIS_KEY = "reducedEmojis"sv;
static constexpr auto UI_DENSITY_KEY = "density"sv;
static constexpr auto COMPACT_TAB_TITLES_KEY = "compactTabTitles"sv;
static constexpr auto BROWSER_FONT_FAMILY_KEY = "browserFontFamily"sv;
static constexpr auto BROWSER_FONT_SIZE_KEY = "browserFontSize"sv;
static constexpr auto CHROME_ROUNDNESS_KEY = "chromeRoundness"sv;
static constexpr auto SPECIFY_EDGE_HARDNESS_KEY = "specifyEdgeHardness"sv;
static constexpr auto MAC_WINDOW_CONTROL_STYLE_KEY = "macWindowControlStyle"sv;
static constexpr auto MAC_WINDOW_CONTROLS_ON_LEFT_KEY = "macWindowControlsOnLeft"sv;
static constexpr auto LOW_MOTION_KEY = "lowMotion"sv;
static constexpr auto BRAND_BAND_BELOW_TABS_KEY = "brandBandBelowTabs"sv;
static constexpr auto SHOW_STATUS_BAR_KEY = "showStatusBar"sv;
static constexpr auto NEW_TAB_BACKGROUND_KEY = "newTabBackground"sv;

static constexpr size_t MAX_NEW_TAB_BACKGROUND_BYTES = 16 * 1024;

struct BackgroundControlDefinition {
    StringView pattern;
    StringView key;
    bool is_toggle;
    double minimum;
    double maximum;
};

static constexpr Array<BackgroundControlDefinition, 149> BACKGROUND_CONTROL_DEFINITIONS {{
    { "clanker-routefield"sv, "speedGain"sv, false, 0, 200 },
    { "clanker-routefield"sv, "gridDensity"sv, false, 50, 200 },
    { "clanker-routefield"sv, "activity"sv, false, 0, 200 },
    { "clanker-routefield"sv, "speed"sv, false, 0, 250 },
    { "clanker-routefield"sv, "trackBrightness"sv, false, 0, 100 },
    { "clanker-kene-weave"sv, "speedGain"sv, false, 0, 200 },
    { "clanker-kene-weave"sv, "advancedSettings"sv, true, 0, 0 },
    { "clanker-kene-weave"sv, "pulseVariation"sv, false, 0, 100 },
    { "clanker-kene-weave"sv, "pulseSpeed"sv, false, 10, 400 },
    { "clanker-kene-weave"sv, "weaveIntensity"sv, false, 0, 100 },
    { "clanker-kene-weave"sv, "snakeIntensity"sv, false, 0, 100 },
    { "clanker-kene-weave"sv, "snakeCount"sv, false, 1, 128 },
    { "clanker-kene-weave"sv, "snakeSpeed"sv, false, 25, 500 },
    { "clanker-kene-weave"sv, "snakeSpeedVariation"sv, false, 0, 100 },
    { "clanker-kene-weave"sv, "snakeLengthVariation"sv, false, 0, 100 },
    { "clanker-kene-weave"sv, "snakeLifetimeVariation"sv, false, 0, 100 },
    { "clanker-kene-weave"sv, "shorterLifetimeScale"sv, false, 0, 200 },
    { "clanker-kene-weave"sv, "longerLifetimeScale"sv, false, 0, 200 },
    { "clanker-kene-weave"sv, "pulseWeave"sv, true, 0, 0 },
    { "clanker-kene-weave"sv, "pulseSnakes"sv, true, 0, 0 },
    { "clanker-kene-weave"sv, "snakeSpeedVariationToggle"sv, true, 0, 0 },
    { "clanker-kene-weave"sv, "snakePaintTrail"sv, true, 0, 0 },
    { "clanker-kene-weave"sv, "shorterLastLonger"sv, true, 0, 0 },
    { "clanker-kene-weave"sv, "longerDisappearSooner"sv, true, 0, 0 },
    { "clanker-signal-weave"sv, "speedGain"sv, false, 0, 200 },
    { "clanker-signal-weave"sv, "advancedSettings"sv, true, 0, 0 },
    { "clanker-signal-weave"sv, "gridResolution"sv, false, 60, 180 },
    { "clanker-signal-weave"sv, "signalActivity"sv, false, 0, 100 },
    { "clanker-lcars"sv, "speedGain"sv, false, 0, 200 },
    { "clanker-lcars"sv, "statusSweepSpeed"sv, false, 25, 400 },
    { "clanker-lcars"sv, "advancedSettings"sv, true, 0, 0 },
    { "clanker-lcars"sv, "visualMode"sv, false, 0, 1 },
    { "clanker-lcars"sv, "statusSweepDirection"sv, false, 0, 1 },
    { "clanker-lcars"sv, "mode"sv, false, 0, 3 },
    { "clanker-lcars"sv, "sweepStyle"sv, false, 0, 3 },
    { "clanker-lcars"sv, "scanSpeed"sv, false, 0, 300 },
    { "clanker-lcars"sv, "beamWidth"sv, false, 5, 80 },
    { "clanker-lcars"sv, "scanRange"sv, false, 20, 100 },
    { "clanker-lcars"sv, "sensitivity"sv, false, 0, 100 },
    { "clanker-lcars"sv, "contactDensity"sv, false, 0, 48 },
    { "clanker-lcars"sv, "persistence"sv, false, 1, 15 },
    { "clanker-lcars"sv, "contactSize"sv, false, 50, 200 },
    { "clanker-lcars"sv, "sweepBrightness"sv, false, 0, 100 },
    { "clanker-lcars"sv, "gridDetail"sv, false, 0, 100 },
    { "clanker-lcars"sv, "scannerHeight"sv, false, 10, 40 },
    { "clanker-lcars"sv, "showReadouts"sv, true, 0, 0 },
    { "clanker-lcars"sv, "showTrails"sv, true, 0, 0 },
    { "clanker-lcars"sv, "anomalyChance"sv, false, 0, 30 },
    { "clanker-gem-drift"sv, "speedGain"sv, false, 0, 200 },
    { "clanker-gem-drift"sv, "advancedSettings"sv, true, 0, 0 },
    { "clanker-gem-drift"sv, "driftSpeed"sv, false, 25, 500 },
    { "clanker-gem-drift"sv, "driftSpeedVariation"sv, false, 0, 100 },
    { "clanker-gem-drift"sv, "gemSizeVariation"sv, false, 0, 999 },
    { "clanker-gem-drift"sv, "gemSizeFloor"sv, false, 0, 1000 },
    { "clanker-gem-drift"sv, "gemSizeCeiling"sv, false, 0, 1000 },
    { "clanker-gem-drift"sv, "intensityVariation"sv, false, 0, 999 },
    { "clanker-gem-drift"sv, "middleIntensity"sv, false, 0, 200 },
    { "clanker-gem-drift"sv, "totalQuantity"sv, false, 0, 250 },
    { "clanker-gem-drift"sv, "glowLikelihood"sv, false, 0, 100 },
    { "clanker-gem-drift"sv, "rotationLikelihood"sv, false, 0, 100 },
    { "clanker-gem-drift"sv, "rotationSpeed"sv, false, 0, 500 },
    { "clanker-gem-drift"sv, "rotationSpeedVariation"sv, false, 0, 100 },
    { "clanker-emoji-drift"sv, "speedGain"sv, false, 0, 200 },
    { "clanker-emoji-drift"sv, "advancedSettings"sv, true, 0, 0 },
    { "clanker-emoji-drift"sv, "driftSpeed"sv, false, 0, 200 },
    { "clanker-emoji-drift"sv, "driftSpeedVariation"sv, false, 0, 100 },
    { "clanker-emoji-drift"sv, "gemSizeVariation"sv, false, 0, 999 },
    { "clanker-emoji-drift"sv, "gemSizeFloor"sv, false, 0, 1000 },
    { "clanker-emoji-drift"sv, "gemSizeCeiling"sv, false, 0, 1000 },
    { "clanker-emoji-drift"sv, "intensityVariation"sv, false, 0, 999 },
    { "clanker-emoji-drift"sv, "middleIntensity"sv, false, 0, 200 },
    { "clanker-emoji-drift"sv, "totalQuantity"sv, false, 0, 250 },
    { "clanker-emoji-drift"sv, "glowLikelihood"sv, false, 0, 100 },
    { "clanker-emoji-drift"sv, "rotationLikelihood"sv, false, 0, 100 },
    { "clanker-emoji-drift"sv, "rotationSpeed"sv, false, 0, 500 },
    { "clanker-emoji-drift"sv, "rotationSpeedVariation"sv, false, 0, 100 },
    { "clanker-emoji-drift"sv, "emojiKitchenLikelihood"sv, false, 0, 100 },
    { "clanker-emoji-drift"sv, "useOneEmojiPool"sv, true, 0, 0 },
    { "clanker-matrix-rain"sv, "speedGain"sv, false, 0, 200 },
    { "clanker-matrix-rain"sv, "advancedSettings"sv, true, 0, 0 },
    { "clanker-matrix-rain"sv, "splashQuantity"sv, false, 0.3, 4 },
    { "clanker-matrix-rain"sv, "splashRainSpeed"sv, false, 0.1, 4 },
    { "clanker-matrix-rain"sv, "splashRainFlicker"sv, false, 0, 1 },
    { "clanker-matrix-rain"sv, "splashRainSpread"sv, false, 0, 4 },
    { "clanker-matrix-rain"sv, "splashRainReverseChance"sv, false, 0, 100 },
    { "clanker-matrix-rain"sv, "splashCharVariety"sv, false, 0.05, 1 },
    { "clanker-matrix-rain"sv, "splashMinOpacity"sv, false, 0.02, 1 },
    { "clanker-matrix-rain"sv, "splashMaxOpacity"sv, false, 0.02, 1 },
    { "clanker-matrix-rain"sv, "splashSizeVariance"sv, false, 0, 1.4 },
    { "clanker-matrix-rain"sv, "splashColorVariance"sv, false, 0, 1 },
    { "clanker-matrix-rain"sv, "splashRainDown"sv, true, 0, 0 },
    { "clanker-matrix-rain"sv, "splashRainWaves"sv, true, 0, 0 },
    { "clanker-matrix-rain"sv, "splashColorVarianceEnabled"sv, true, 0, 0 },
    { "clanker-matrix-rain"sv, "splashRareUpward"sv, true, 0, 0 },
    { "clanker-matrix-rain"sv, "splashEmojiMix"sv, true, 0, 0 },
    { "clanker-matrix-rain"sv, "splashEmojiRarity"sv, false, 1, 1e+07 },
    { "clanker-matrix-rain"sv, "emojiKitchenLikelihood"sv, false, 0, 100 },
    { "clanker-matrix-rain"sv, "useOneEmojiPool"sv, true, 0, 0 },
    { "clanker-emoji-rain"sv, "speedGain"sv, false, 0, 200 },
    { "clanker-emoji-rain"sv, "advancedSettings"sv, true, 0, 0 },
    { "clanker-emoji-rain"sv, "splashQuantity"sv, false, 0.3, 4 },
    { "clanker-emoji-rain"sv, "splashRainSpeed"sv, false, 0.1, 4 },
    { "clanker-emoji-rain"sv, "splashRainFlicker"sv, false, 0, 1 },
    { "clanker-emoji-rain"sv, "splashRainSpread"sv, false, 0, 4 },
    { "clanker-emoji-rain"sv, "splashRainReverseChance"sv, false, 0, 100 },
    { "clanker-emoji-rain"sv, "splashCharVariety"sv, false, 0.05, 1 },
    { "clanker-emoji-rain"sv, "splashMinOpacity"sv, false, 0.02, 1 },
    { "clanker-emoji-rain"sv, "splashMaxOpacity"sv, false, 0.02, 1 },
    { "clanker-emoji-rain"sv, "splashSizeVariance"sv, false, 0, 1.4 },
    { "clanker-emoji-rain"sv, "splashColorVariance"sv, false, 0, 1 },
    { "clanker-emoji-rain"sv, "splashRainDown"sv, true, 0, 0 },
    { "clanker-emoji-rain"sv, "splashRainWaves"sv, true, 0, 0 },
    { "clanker-emoji-rain"sv, "splashColorVarianceEnabled"sv, true, 0, 0 },
    { "clanker-emoji-rain"sv, "splashRareUpward"sv, true, 0, 0 },
    { "clanker-emoji-rain"sv, "emojiKitchenLikelihood"sv, false, 0, 100 },
    { "clanker-emoji-rain"sv, "useOneEmojiPool"sv, true, 0, 0 },
    { "clanker-starfield"sv, "flightTilt"sv, false, -90, 90 },
    { "clanker-starfield"sv, "heading"sv, false, 0, 359 },
    { "clanker-starfield"sv, "speed"sv, false, 0, 3 },
    { "clanker-starfield"sv, "thickness"sv, false, 0.25, 3 },
    { "clanker-starfield"sv, "trailLength"sv, false, 0.1, 5 },
    { "clanker-starfield"sv, "twist"sv, false, -1, 1 },
    { "clanker-starfield"sv, "noise"sv, false, 0, 1 },
    { "clanker-starfield"sv, "orientation"sv, false, -180, 180 },
    { "clanker-starfield"sv, "density"sv, false, 0.1, 6 },
    { "clanker-starfield"sv, "folds"sv, false, 2, 12 },
    { "clanker-starfield"sv, "radialSpread"sv, false, 0.25, 2 },
    { "clanker-starfield"sv, "centerX"sv, false, 0.05, 0.95 },
    { "clanker-starfield"sv, "centerY"sv, false, 0.05, 0.95 },
    { "clanker-starfield"sv, "whiteTips"sv, true, 0, 0 },
    { "clanker-starfield"sv, "advancedSettings"sv, true, 0, 0 },
    { "clanker-starfield"sv, "animateTwist"sv, true, 0, 0 },
    { "clanker-starfield"sv, "animateNoise"sv, true, 0, 0 },
    { "clanker-starfield"sv, "animateSymmetry"sv, true, 0, 0 },
    { "clanker-starfield"sv, "projection"sv, false, 0, 0 },
    { "clanker-starfield"sv, "direction"sv, false, 0, 0 },
    { "clanker-starfield"sv, "colorMode"sv, false, 0, 0 },
    { "clanker-starfield"sv, "headStyle"sv, false, 0, 0 },
    { "clanker-starfield"sv, "center"sv, false, 0, 0 },
    { "clanker-starfield"sv, "tunnelBackground"sv, false, 0, 0 },
    { "clanker-starfield"sv, "symmetry"sv, false, 0, 0 },

    { "clanker-blueprint"sv, "speedGain"sv, false, 0, 200 },
    { "synapse"sv, "speedGain"sv, false, 0, 200 },
    { "rain"sv, "speedGain"sv, false, 0, 200 },
    { "constellations"sv, "speedGain"sv, false, 0, 200 },
    { "perlin-flow"sv, "speedGain"sv, false, 0, 200 },
    { "petals"sv, "speedGain"sv, false, 0, 200 },
    { "sparkles"sv, "speedGain"sv, false, 0, 200 },
    { "embers"sv, "speedGain"sv, false, 0, 200 },
}};

static BackgroundControlDefinition const* background_control_definition(StringView pattern, StringView key)
{
    for (auto const& definition : BACKGROUND_CONTROL_DEFINITIONS) {
        if (definition.pattern == pattern && definition.key == key)
            return &definition;
    }
    // Signal Weave inherits the full Kene registry plus its own grid and traffic controls.
    if (pattern == "clanker-signal-weave"sv)
        return background_control_definition("clanker-kene-weave"sv, key);
    return nullptr;
}

static JsonObject normalize_background_controls(JsonObject const& raw)
{
    JsonObject normalized;
    auto serialized_raw = raw.serialized();
    if (serialized_raw.bytes().size() > MAX_NEW_TAB_BACKGROUND_BYTES)
        return normalized;
    raw.for_each_member([&](auto const& pattern, JsonValue const& pattern_values) {
        if (!pattern_values.is_object())
            return;
        JsonObject values;
        pattern_values.as_object().for_each_member([&](auto const& key, JsonValue const& value) {
            auto const* definition = background_control_definition(pattern, key);
            if (!definition)
                return;
            if (pattern == "clanker-lcars"sv && key.is_one_of("visualMode"sv, "statusSweepDirection"sv)) {
                auto is_mode = key == "visualMode"sv;
                auto first = is_mode ? "classic"sv : "ltr"sv;
                auto second = is_mode ? "status-sweep"sv : "rtl"sv;
                if (value.is_string()) {
                    auto name = value.as_string().bytes_as_string_view();
                    if (name.is_one_of(first, second))
                        values.set(key, value);
                } else if (auto old_index = value.get_double_with_precision_loss(); old_index == 0.0 || old_index == 1.0) {
                    values.set(key, MUST(String::from_utf8(*old_index == 0 ? first : second)));
                }
                return;
            }
            if (pattern == "clanker-starfield"sv && key.is_one_of("projection"sv, "direction"sv, "colorMode"sv, "headStyle"sv, "center"sv, "tunnelBackground"sv, "symmetry"sv)) {
                if (!value.is_string())
                    return;
                auto name = value.as_string().bytes_as_string_view();
                if ((key == "projection"sv && name.is_one_of("parallel"sv, "perspective"sv))
                || (key == "direction"sv && name.is_one_of("inward"sv, "outward"sv))
                || (key == "colorMode"sv && name.is_one_of("theme"sv, "white"sv))
                || (key == "headStyle"sv && name.is_one_of("point"sv, "emoji"sv, "ascii"sv))
                || (key == "center"sv && name.is_one_of("stars"sv, "light"sv, "hole"sv))
                || (key == "tunnelBackground"sv && name.is_one_of("none"sv, "rings"sv, "grid"sv))
                || (key == "symmetry"sv && name.is_one_of("none"sv, "radial"sv, "kaleidoscope"sv)))
                    values.set(key, value);
                return;
            }
            if (definition->is_toggle) {
                if (value.is_bool())
                    values.set(key, JsonValue { value.as_bool() });
                return;
            }
            auto number = value.get_double_with_precision_loss();
            if (!number.has_value() || !std::isfinite(*number))
                return;
            values.set(key, JsonValue { clamp(*number, definition->minimum, definition->maximum) });
        });
        if ((pattern == "clanker-gem-drift"sv || pattern == "clanker-emoji-drift"sv)) {
            auto floor = values.get_double_with_precision_loss("gemSizeFloor"sv);
            auto ceiling = values.get_double_with_precision_loss("gemSizeCeiling"sv);
            if (floor.has_value() && ceiling.has_value() && *floor > *ceiling)
                values.set("gemSizeFloor"sv, JsonValue { *ceiling });
        }
        if (!values.is_empty())
            normalized.set(pattern, JsonValue { move(values) });
    });
    return normalized;
}

static constexpr auto SEARCH_ENGINE_REMOVED_BUILTINS_KEY = "removedBuiltinEngineIds"sv;

static constexpr auto WINDOW_SETTINGS_KEY = "window"sv;
static constexpr auto WINDOW_POSITION_KEY = "position"sv;
static constexpr auto WINDOW_X_KEY = "x"sv;
static constexpr auto WINDOW_Y_KEY = "y"sv;
static constexpr auto WINDOW_SIZE_KEY = "size"sv;
static constexpr auto WINDOW_WIDTH_KEY = "width"sv;
static constexpr auto WINDOW_HEIGHT_KEY = "height"sv;
static constexpr auto WINDOW_MAXIMIZED_KEY = "maximized"sv;

static constexpr auto CONTENT_SETTINGS_KEY = "content"sv;
static constexpr auto DEFAULT_ZOOM_LEVEL_FACTOR_KEY = "defaultZoomLevelFactor"sv;
static constexpr auto BACKGROUND_ONLY_PER_HOST_KEY = "backgroundOnlyPerHost"sv;
static constexpr auto FORCE_DARK_PER_HOST_KEY = "forceDarkPerHost"sv;
static constexpr auto ZOOM_PER_HOST_KEY = "zoomPerHost"sv;
static constexpr auto ENABLE_FORCE_DARK_KEY = "enableForceDark"sv;
static constexpr auto FORCE_DARK_OPTIONS_KEY = "forceDarkOptions"sv;
static constexpr auto ELEMENT_BACKGROUND_SELECTORS_KEY = "elementBackgroundSelectorsPerHost"sv;
static constexpr auto ELEMENT_INVERT_SELECTORS_KEY = "elementInvertSelectorsPerHost"sv;


static Optional<JsonObject> process_force_dark_options(JsonObject request)
{
    auto response = Web::Appearance::process(JsonValue { move(request) });
    if (response.is_error() || !response.value().is_object())
        return {};
    auto const& object = response.value().as_object();
    if (!object.get_bool("ok"sv).value_or(false))
        return {};
    auto options = object.get_object("options"sv);
    if (!options.has_value())
        return {};
    return *options;
}

static JsonObject default_force_dark_options()
{
    JsonObject request;
    request.set("operation"sv, "defaults"sv);
    if (auto options = process_force_dark_options(move(request)); options.has_value())
        return options.release_value();
    warnln("Common appearance policy could not supply its force-dark defaults; using a safe empty options object");
    return {};
}

static Optional<JsonObject> normalize_force_dark_options(JsonObject const& options)
{
    JsonObject request;
    request.set("operation"sv, "normalize"sv);
    request.set("options"sv, options);
    return process_force_dark_options(move(request));
}

static constexpr auto TAB_SETTINGS_KEY = "tabs"sv;
static constexpr auto TAB_BAR_POSITION_KEY = "tabBarPosition"sv;
static constexpr auto TABS_ON_TOP_KEY = "tabsOnTop"sv;
static constexpr auto SHOW_TAB_CLOSE_BUTTON_KEY = "showTabCloseButton"sv;
static constexpr auto RESERVE_TAB_CLOSE_SPACE_KEY = "reserveTabCloseSpace"sv;
static constexpr auto TAB_CLOSE_BUTTON_POLICY_KEY = "tabCloseButtonPolicy"sv;
static constexpr auto TAB_CLOSE_BUTTON_SIDE_KEY = "tabCloseButtonSide"sv;
static constexpr auto TAB_OVERFLOW_MODE_KEY = "tabOverflowMode"sv;
static constexpr auto ACTIVE_TAB_MINIMUM_WIDTH_KEY = "activeTabMinimumWidth"sv;
static constexpr auto LIMIT_TAB_WIDTH_KEY = "limitTabWidth"sv;
static constexpr auto MAXIMUM_TAB_WIDTH_KEY = "maximumTabWidth"sv;
static constexpr auto HIDE_PINNED_TAB_TITLES_KEY = "hidePinnedTabTitles"sv;
static constexpr auto HORIZONTAL_TAB_ALIGNMENT_KEY = "horizontalTabAlignment"sv;
static constexpr auto COMPACT_TAB_STYLE_KEY = "compactTabStyle"sv;
static constexpr auto STACKING_ENABLED_KEY = "stackingEnabled"sv;
static constexpr auto STACKING_DROP_DELAY_MS_KEY = "stackingDropDelayMs"sv;
static constexpr auto OPEN_NEW_TABS_IN_CURRENT_STACK_KEY = "openNewTabsInCurrentStack"sv;
static constexpr auto ACTIVATE_RELATED_TAB_ON_CLOSE_KEY = "activateRelatedTabOnClose"sv;
static constexpr auto CLOSE_TAB_ACTIVATION_POLICY_KEY = "closeTabActivationPolicy"sv;
static constexpr auto FOCUS_PAGE_ON_NEW_TAB_KEY = "focusPageOnNewTab"sv;
static constexpr auto NEW_TAB_POSITION_KEY = "newTabPosition"sv;
static constexpr auto DUPLICATE_TAB_POSITION_KEY = "duplicateTabPosition"sv;
static constexpr auto TAB_LOAD_POLICY_KEY = "tabLoadPolicy"sv;
static constexpr auto TAB_LOAD_THRESHOLD_KEY = "tabLoadThreshold"sv;
static constexpr auto OPEN_LINKS_IN_BACKGROUND_KEY = "openLinksInBackground"sv;
static constexpr auto KEEP_WINDOW_OPEN_ON_LAST_TAB_KEY = "keepWindowOpenOnLastTab"sv;
static constexpr auto CONFIRM_CLOSE_TABS_KEY = "confirmCloseTabs"sv;
static constexpr auto CONFIRM_CLOSE_TAB_THRESHOLD_KEY = "confirmCloseTabThreshold"sv;
static constexpr auto LEAF_DOUBLE_CLICK_ACTION_KEY = "leafDoubleClickAction"sv;
static constexpr auto INLINE_ADDRESS_EDITING_KEY = "inlineAddressEditing"sv;
static constexpr auto STARTUP_SETTINGS_KEY = "startup"sv;
static constexpr auto STARTUP_MODE_KEY = "mode"sv;
static constexpr auto HOMEPAGE_URL_KEY = "homepageURL"sv;
static constexpr auto START_PAGE_URL_KEY = "startPageURL"sv;
static constexpr auto STARTUP_URLS_KEY = "startupURLs"sv;
static constexpr auto LAZY_RESTORE_TABS_KEY = "lazyRestoreTabs"sv;
static constexpr auto NEW_TAB_PAGE_MODE_KEY = "newTabPageMode"sv;
static constexpr auto SPECIFIC_NEW_TAB_PAGE_URL_KEY = "specificNewTabPageURL"sv;
static constexpr auto SETTINGS_SCHEMA_VERSION_KEY = "settingsSchemaVersion"sv;
static constexpr size_t MAX_STARTUP_URLS = 32;
static constexpr size_t MAX_STARTUP_URL_BYTES = 4096;
static constexpr size_t MAX_BROWSER_FONT_FAMILY_BYTES = 128;
static constexpr auto GESTURE_SETTINGS_KEY = "gestures"sv;
static constexpr auto MOUSE_SETTINGS_KEY = "mouse"sv;
static constexpr auto HORIZONTAL_TAB_MIN_WIDTH_PRESET_KEY = "horizontalTabSize"sv;
static constexpr auto VERTICAL_TABS_ENABLED_KEY = "verticalTabsEnabled"sv;
static constexpr auto VERTICAL_TABS_EXPANDED_KEY = "verticalTabsExpanded"sv;
static constexpr auto OPEN_SETTINGS_IN_NEW_WINDOW_KEY = "openSettingsInNewWindow"sv;
static constexpr auto VERTICAL_TABS_EXPAND_ON_HOVER_KEY = "verticalTabsExpandOnHover"sv;
static constexpr auto VERTICAL_TABS_POSITION_KEY = "verticalTabsPosition"sv;
static constexpr auto EXTENSION_SIDE_PANEL_WIDTH_KEY = "extensionSidePanelWidth"sv;
static constexpr auto VERTICAL_TABS_EXPANDED_WIDTH_KEY = "verticalTabsExpandedWidth"sv;
static constexpr auto EVERYTHING_IN_SIDEBAR_KEY = "everythingInSidebar"sv;
static constexpr auto TAB_STACK_PRESENTATION_KEY = "tabStackPresentation"sv;
static constexpr auto AUTOMATIC_HIBERNATION_ENABLED_KEY = "automaticHibernationEnabled"sv;
static constexpr auto AUTOMATIC_HIBERNATION_TIMEOUT_MINUTES_KEY = "automaticHibernationTimeoutMinutes"sv;
static constexpr auto HIBERNATION_SITE_EXCLUSIONS_KEY = "hibernationSiteExclusions"sv;
static constexpr auto REMOVE_TAB_SPACING_MAXIMIZED_KEY = "removeTabSpacingMaximized"sv;
static constexpr auto ALIGN_NEXT_CLOSE_BUTTON_KEY = "alignNextCloseButton"sv;
static constexpr auto AUTO_OPEN_STACK_EDITOR_KEY = "autoOpenStackEditor"sv;
static constexpr auto SHOW_TAB_PREVIEW_POPUP_KEY = "showTabPreviewPopup"sv;
static constexpr auto SHOW_TAB_THUMBNAILS_KEY = "showTabThumbnails"sv;
static constexpr auto TAB_THUMBNAIL_HEIGHT_KEY = "tabThumbnailHeight"sv;
static constexpr auto SHOW_TAB_MEMORY_USAGE_KEY = "showTabMemoryUsage"sv;
static constexpr auto DIM_HIBERNATED_TABS_KEY = "dimHibernatedTabs"sv;
static constexpr auto DETECT_PAGE_TITLE_NOTIFICATIONS_KEY = "detectPageTitleNotifications"sv;
static constexpr auto SHOW_UNREAD_INDICATORS_KEY = "showUnreadIndicators"sv;
static constexpr auto UNREAD_INDICATOR_STYLE_KEY = "unreadIndicatorStyle"sv;
static constexpr auto INACTIVE_TAB_DAYS_KEY = "inactiveTabDays"sv;
static constexpr auto LOAD_PROGRESS_MODE_KEY = "loadProgressMode"sv;
static constexpr auto CYCLE_ORDER_KEY = "cycleOrder"sv;
static constexpr auto SHOW_TAB_CYCLER_KEY = "showTabCycler"sv;
static constexpr auto CYCLER_PRESENTATION_KEY = "cyclerPresentation"sv;
static constexpr auto SWITCH_TABS_BY_SCROLLING_KEY = "switchTabsByScrolling"sv;
static constexpr auto MINIMIZE_ACTIVE_TAB_KEY = "minimizeActiveTab"sv;
static constexpr auto TAB_SELECTION_ENABLED_KEY = "tabSelectionEnabled"sv;
static constexpr auto INCLUDE_ACTIVE_TAB_IN_INITIAL_SELECTION_KEY = "includeActiveTabInInitialSelection"sv;
static constexpr auto AUDIO_POLICY_KEY = "audioPolicy"sv;
static constexpr auto TILING_ENABLED_KEY = "tilingEnabled"sv;
static constexpr auto SHOW_TITLE_BAR_ON_EACH_TILE_KEY = "showTitleBarOnEachTile"sv;
static constexpr auto DISCARD_HIDDEN_TABS_AFTER_MINUTES_KEY = "discardHiddenTabsAfterMinutes"sv;
static constexpr auto TAB_PROCESSES_KEY = "tabProcesses"sv;
static constexpr size_t MAX_HIBERNATION_SITE_EXCLUSIONS = 256;
static constexpr size_t MAX_HIBERNATION_SITE_BYTES = 512;

static ErrorOr<void> write_settings_json_atomically(ByteString const& path, JsonValue const& value, Function<ErrorOr<void>()> before_replace)
{
    auto directory = LexicalPath { path }.parent();
    TRY(Core::Directory::create(directory, Core::Directory::CreateDirectories::Yes));

#if defined(AK_OS_WINDOWS)
    auto temporary_path = ByteString::formatted("{}.tmp.{:016x}", path, get_random<u64>());
    auto file = TRY(Core::File::open(temporary_path, Core::File::OpenMode::Write | Core::File::OpenMode::MustBeNew));
    ArmedScopeGuard remove_temporary = [&] {
        file->close();
        (void)FileSystem::remove(temporary_path, FileSystem::RecursionMode::Disallowed);
    };
#else
    StringBuilder template_builder;
    template_builder.append(path);
    template_builder.append(".tmp.XXXXXX"sv);
    auto template_text = TRY(template_builder.to_string());
    auto template_length = template_text.bytes().size();
    int temporary_fd = -1;
    auto mutable_template = TRY(ByteString::create_and_overwrite(template_length + 1, [&](Bytes bytes) -> ErrorOr<void> {
        memcpy(bytes.data(), template_text.bytes().data(), template_length);
        bytes[template_length] = '\0';
        temporary_fd = TRY(Core::System::mkstemp(Span<char> { reinterpret_cast<char*>(bytes.data()), bytes.size() }));
        return {};
    }));
    auto temporary_path = StringView { mutable_template.bytes().data(), template_length };
    ArmedScopeGuard remove_temporary = [&] {
        if (temporary_fd >= 0)
            (void)Core::System::close(temporary_fd);
        (void)Core::System::unlink(temporary_path);
    };
    auto file = TRY(Core::File::adopt_fd(temporary_fd, Core::File::OpenMode::Write));
    temporary_fd = -1;
#endif
    auto serialized = value.serialized();
    TRY(file->write_until_depleted(serialized.bytes()));
    file->close();
    if (before_replace)
        TRY(before_replace());
    TRY(FileSystem::replace_file_without_copy(path, temporary_path));
    remove_temporary.disarm();
    return {};
}
static constexpr auto KEEP_SPARE_WEB_CONTENT_PROCESS_KEY = "keepSpareWebContentProcess"sv;

static constexpr auto BROWSING_BEHAVIOR_KEY = "browsingBehavior"sv;
static constexpr auto ENABLE_AUTOSCROLL_KEY = "enableAutoscroll"sv;
static constexpr auto ENABLE_PRIMARY_PASTE_KEY = "enablePrimaryPaste"sv;

static constexpr auto SEARCH_ENGINE_KEY = "searchEngine"sv;
static constexpr auto SEARCH_ENGINE_CUSTOM_KEY = "custom"sv;
static constexpr auto SEARCH_ENGINE_BUILTIN_OVERRIDES_KEY = "builtinOverrides"sv;
static constexpr auto SEARCH_ENGINE_NAME_KEY = "name"sv;
static constexpr auto SEARCH_ENGINE_URL_KEY = "url"sv;
static constexpr auto SEARCH_ENGINE_ID_KEY = "id"sv;
static constexpr auto SEARCH_ENGINE_NICKNAME_KEY = "nickname"sv;
static constexpr auto SEARCH_ENGINE_ORDER_KEY = "order"sv;
static constexpr auto SEARCH_ENGINE_METHOD_KEY = "method"sv;
static constexpr auto SEARCH_ENGINE_PARAMETERS_KEY = "parameters"sv;
static constexpr auto SEARCH_ENGINE_IMAGE_KEY = "imageSearch"sv;
static constexpr auto SEARCH_SUGGESTIONS_URL_KEY = "suggestionsUrl"sv;
static constexpr auto SEARCH_ENGINE_ENABLED_KEY = "enabled"sv;
static constexpr auto SEARCH_ENGINE_SUGGESTIONS_FORMAT_KEY = "suggestionsFormat"sv;

static JsonObject serialize_search_engine_record(SearchEngine const& engine, bool include_enabled)
{
    JsonObject record;
    record.set(SEARCH_ENGINE_NAME_KEY, engine.name);
    record.set(SEARCH_ENGINE_URL_KEY, engine.query_url);
    record.set(SEARCH_ENGINE_ID_KEY, engine.id);
    record.set(SEARCH_ENGINE_NICKNAME_KEY, engine.nickname);
    record.set(SEARCH_ENGINE_ORDER_KEY, engine.order);
    record.set(SEARCH_ENGINE_METHOD_KEY, engine.query_method == SearchRequestMethod::Get ? "get"sv : "post-form"sv);
    auto serialize_parameters = [](ReadonlySpan<SearchParameter> source) {
        JsonArray output;
        for (auto const& parameter : source) {
            JsonObject field;
            field.set("name"sv, parameter.name);
            field.set("value"sv, parameter.value_template);
            output.must_append(move(field));
        }
        return output;
    };
    if (!engine.query_parameters.is_empty())
        record.set(SEARCH_ENGINE_PARAMETERS_KEY, serialize_parameters(engine.query_parameters));
    if (engine.image_search.has_value()) {
        JsonObject image;
        image.set("url"sv, engine.image_search->action_url);
        image.set("method"sv, engine.image_search->method == SearchRequestMethod::Get ? "get"sv : "post-form"sv);
        image.set("parameters"sv, serialize_parameters(engine.image_search->parameters));
        record.set(SEARCH_ENGINE_IMAGE_KEY, move(image));
    }
    if (engine.suggestions.has_value()) {
        record.set(SEARCH_SUGGESTIONS_URL_KEY, engine.suggestions->query_url);
        StringView format = "open-search"sv;
        if (engine.suggestions->response_format == SearchSuggestionsFormat::DuckDuckGo)
            format = "duckduckgo"sv;
        else if (engine.suggestions->response_format == SearchSuggestionsFormat::Yahoo)
            format = "yahoo"sv;
        record.set(SEARCH_ENGINE_SUGGESTIONS_FORMAT_KEY, format);
    } else if (engine.suggestions_url.has_value())
        record.set(SEARCH_SUGGESTIONS_URL_KEY, *engine.suggestions_url);
    if (include_enabled)
        record.set(SEARCH_ENGINE_ENABLED_KEY, engine.enabled);
    return record;
}

static String generated_search_engine_nickname(StringView name)
{
    StringBuilder nickname;
    bool pending_separator = false;
    auto lower_name = name.to_ascii_lowercase_string();
    for (auto byte : lower_name.bytes()) {
        if (is_ascii_alphanumeric(byte) || byte == '.' || byte == '_' || byte == '-') {
            if (pending_separator && !nickname.is_empty() && nickname.length() < 32)
                nickname.append('-');
            pending_separator = false;
            if (nickname.length() < 32)
                nickname.append(static_cast<char>(byte));
        } else {
            pending_separator = true;
        }
    }
    auto result = MUST(nickname.to_string());
    if (result.is_empty())
        return "engine"_string;
    return result;
}

static bool search_engine_name_is_in_use(StringView name, Vector<SearchEngine> const& builtin_engines, Vector<SearchEngine> const& custom_engines, Optional<StringView> ignored_engine_id = {})
{
    auto matches = [&](SearchEngine const& engine) {
        return (!ignored_engine_id.has_value() || engine.id != *ignored_engine_id) && engine.name.equals_ignoring_ascii_case(name);
    };
    return any_of(builtin_engines, matches) || any_of(custom_engines, matches);
}

static bool search_engine_nickname_is_in_use(StringView nickname, Vector<SearchEngine> const& builtin_engines, Vector<SearchEngine> const& custom_engines, SearchEngineSettings const& settings, Optional<StringView> ignored_engine_id = {})
{
    if (any_of(builtin_engines, [&](auto const& engine) { return (!ignored_engine_id.has_value() || engine.id != *ignored_engine_id) && engine.nickname.equals_ignoring_ascii_case(nickname); }))
        return true;
    if (any_of(custom_engines, [&](auto const& engine) { return (!ignored_engine_id.has_value() || engine.id != *ignored_engine_id) && engine.nickname.equals_ignoring_ascii_case(nickname); }))
        return true;
    auto local_nickname = [&](LocalSearchShortcutSettings const& shortcut, StringView fallback) {
        return shortcut.nickname.is_empty() ? fallback : shortcut.nickname.bytes_as_string_view();
    };
    return local_nickname(settings.bookmarks_shortcut, "bookmarks"sv).equals_ignoring_ascii_case(nickname)
        || local_nickname(settings.history_shortcut, "history"sv).equals_ignoring_ascii_case(nickname)
        || local_nickname(settings.tabs_shortcut, "tabs"sv).equals_ignoring_ascii_case(nickname);
}

static String unique_search_engine_nickname(StringView name, Vector<SearchEngine> const& builtin_engines, Vector<SearchEngine> const& custom_engines, SearchEngineSettings const& settings, Optional<StringView> ignored_engine_id = {})
{
    auto base = generated_search_engine_nickname(name);
    if (!search_engine_nickname_is_in_use(base, builtin_engines, custom_engines, settings, ignored_engine_id))
        return base;

    auto maximum_suffix = custom_engines.size() + builtin_engines.size() + 4;
    for (size_t suffix = 2; suffix <= maximum_suffix; ++suffix) {
        auto suffix_text = MUST(String::formatted("-{}", suffix));
        auto max_base_length = 32 - suffix_text.bytes().size();
        auto base_view = base.bytes_as_string_view().substring_view(0, min(base.bytes().size(), max_base_length));
        auto candidate = MUST(String::formatted("{}{}", base_view, suffix_text));
        if (!search_engine_nickname_is_in_use(candidate, builtin_engines, custom_engines, settings, ignored_engine_id))
            return candidate;
    }
    VERIFY_NOT_REACHED();
}
static constexpr auto SEARCH_ENGINE_PRIVATE_ID_KEY = "privateEngineId"sv;
static constexpr auto SEARCH_ENGINE_LAST_SELECTED_ID_KEY = "lastSelectedEngineId"sv;
static constexpr auto SEARCH_ENGINE_IMAGE_ID_KEY = "imageEngineId"sv;
static constexpr auto SEARCH_ADDRESS_ENABLED_KEY = "addressSearchEnabled"sv;
static constexpr auto SEARCH_ADDRESS_SUGGESTIONS_KEY = "addressSuggestionsEnabled"sv;
static constexpr auto SEARCH_DIRECT_SITE_SUGGESTIONS_KEY = "directSiteSuggestionsEnabled"sv;
static constexpr auto SEARCH_FIELD_SUGGESTIONS_KEY = "searchFieldSuggestionsEnabled"sv;
static constexpr auto SEARCH_SUGGESTIONS_NICKNAME_KEY = "suggestionsRequireNickname"sv;
static constexpr auto SEARCH_FIELD_ENABLED_KEY = "searchFieldEnabled"sv;
static constexpr auto SEARCH_FIELD_BUTTON_KEY = "searchFieldIsButton"sv;
static constexpr auto SEARCH_SHOW_NICKNAME_KEY = "showEngineNickname"sv;
static constexpr auto SEARCH_ALWAYS_NEW_TAB_KEY = "alwaysSearchInNewTab"sv;
static constexpr auto SEARCH_SHOW_ICON_KEY = "showEngineIcon"sv;
static constexpr auto SEARCH_DASHBOARD_FIELD_KEY = "searchFieldOnDashboard"sv;
static constexpr auto SEARCH_KEEP_LAST_ENGINE_KEY = "keepLastSelectedEngine"sv;
static constexpr auto SEARCH_RETAIN_TEXT_KEY = "retainTypedSearchText"sv;
static constexpr auto SEARCH_SELECTION_BACKGROUND_KEY = "searchSelectionInBackground"sv;
static constexpr auto SEARCH_LOCAL_BOOKMARKS_ENABLED_KEY = "bookmarksShortcutEnabled"sv;
static constexpr auto SEARCH_LOCAL_BOOKMARKS_NICKNAME_KEY = "bookmarksShortcutNickname"sv;
static constexpr auto SEARCH_LOCAL_HISTORY_ENABLED_KEY = "historyShortcutEnabled"sv;
static constexpr auto SEARCH_LOCAL_HISTORY_NICKNAME_KEY = "historyShortcutNickname"sv;
static constexpr auto SEARCH_LOCAL_TABS_ENABLED_KEY = "tabsShortcutEnabled"sv;
static constexpr auto SEARCH_LOCAL_TABS_NICKNAME_KEY = "tabsShortcutNickname"sv;

static constexpr auto SEARCH_ENGINE_SELECTION_KEY = "engine"sv;
static constexpr auto SEARCH_SUGGESTIONS_ENABLED_KEY = "suggestions"sv;

static constexpr auto SITE_SETTING_FILTER_KEY = "filter"sv;
static constexpr auto SITE_SETTING_POLICY_KEY = "policy"sv;
static constexpr auto SITE_SETTING_SITE_FILTERS_KEY = "siteFilters"sv;

static constexpr auto AUTOPLAY_KEY = "autoplay"sv;

static constexpr auto GLOBAL_PRIVACY_CONTROL_KEY = "globalPrivacyControl"sv;
static constexpr auto CRASH_REPORT_SENDING_KEY = "crashReportSending"sv;

static constexpr auto BACKGROUND_NETWORKING_KEY = "backgroundNetworking"sv;
static constexpr auto BACKGROUND_NETWORKING_ENABLED_KEY = "enabled"sv;
static constexpr auto BACKGROUND_NETWORKING_FEATURES_KEY = "features"sv;
#if defined(LADYBIRD_HAS_UPDATE_CHECK)
static constexpr auto UPDATE_CHECKS_KEY = "updateChecks"sv;
#endif

static constexpr auto CUSTOMIZATION_SITES_KEY = "customizationSites"sv;
static constexpr auto CUSTOMIZATION_DISABLED_SCRIPT_SITES_KEY = "disabledScriptSites"sv;
static constexpr auto CUSTOMIZATION_DISABLED_STYLE_SITES_KEY = "disabledStyleSites"sv;

static constexpr auto CONTENT_BLOCKERS_KEY = "contentBlockers"sv;

struct ContentBlockerPreferenceField {
    StringView key;
    bool ContentBlockerPreferences::*field;
};

static constexpr ContentBlockerPreferenceField content_blocker_preference_fields[] {
    { "enableMyFilters"sv, &ContentBlockerPreferences::enable_my_filters },
    { "useCosmeticFilters"sv, &ContentBlockerPreferences::use_cosmetic_filters },
    { "ignoreGenericCosmeticFilters"sv, &ContentBlockerPreferences::ignore_generic_cosmetic_filters },
    { "blockRemoteFonts"sv, &ContentBlockerPreferences::block_remote_fonts },
    { "blockCspReports"sv, &ContentBlockerPreferences::block_csp_reports },
    { "disablePrefetching"sv, &ContentBlockerPreferences::disable_prefetching },
    { "blockScripting"sv, &ContentBlockerPreferences::block_scripting },
};

static constexpr auto CONTENT_BLOCKER_SUBSCRIPTION_UPDATES_KEY = "contentBlockerSubscriptionUpdates"sv;
static constexpr auto CONTENT_BLOCKER_DISABLED_SITES_KEY = "disabledSites"sv;
static constexpr auto CONTENT_BLOCKER_BUILT_IN_LISTS_KEY = "builtInLists"sv;
static constexpr auto CONTENT_BLOCKER_CUSTOM_SUBSCRIPTIONS_KEY = "customSubscriptions"sv;
static constexpr auto CONTENT_BLOCKER_LOCAL_LISTS_KEY = "localLists"sv;
static constexpr auto CONTENT_BLOCKER_CUSTOM_FILTERS_KEY = "customFilters"sv;
static constexpr auto CONTENT_BLOCKER_DYNAMIC_RULES_KEY = "dynamicRules"sv;
static constexpr auto CONTENT_BLOCKER_SOCIAL_EMBED_TAGS_KEY = "socialEmbedTags"sv;
static constexpr size_t maximum_dynamic_content_blocker_rules_size = Web::DynamicContentBlockingRules::maximum_import_bytes;
static constexpr auto CONTENT_BLOCKER_IDENTIFIER_KEY = "identifier"sv;
static constexpr auto CONTENT_BLOCKER_URL_KEY = "url"sv;
static constexpr auto CONTENT_BLOCKER_NAME_KEY = "name"sv;
static constexpr auto CONTENT_BLOCKER_ENABLED_KEY = "enabled"sv;

static constexpr auto DNS_SETTINGS_KEY = "dnsSettings"sv;

static constexpr auto CONFIG_VARIABLES_KEY = "configVariables"sv;

static bool is_valid_content_blocker_list_identifier(StringView identifier)
{
    return !identifier.is_empty() && identifier.length() <= 128
        && all_of(identifier.bytes(), [](u8 byte) { return is_ascii_alphanumeric(byte) || byte == '-'; });
}

static auto const& CONFIG_VARIABLE_DEFINITIONS = *new Array<ConfigVariableDefinition, static_cast<size_t>(ConfigVariableID::Count)> { {
    {
        .id = ConfigVariableID::ShowWebContentProcessIDInTabTitle,
        .name = "debug.process.show_web_content_process_id"sv,
        .title = "Show WebContent process ID in tab titles"sv,
        .description = "Append the active WebContent process ID to each tab title and tooltip."sv,
        .default_value = false,
        .array_element_type = {},
    },
    {
        .id = ConfigVariableID::ShowAdvancedDebugMenu,
        .name = "debug.ui.show_advanced_debug_menu"sv,
        .title = "Show Debug menu"sv,
        .description = "Show the Debug menu, with tools for inspecting Gribble itself."sv,
        .default_value = false,
        .array_element_type = {},
    },
    {
        .id = ConfigVariableID::ShowTabPerformanceMonitor,
        .name = "debug.ui.show_tab_performance_monitor"sv,
        .title = "Show tab performance monitor"sv,
        .description = "Show per-tab CPU, estimated owned memory, network rates and compositor frame rate in the toolbar."sv,
        .default_value = false,
        .array_element_type = {},
    },
    {
        .id = ConfigVariableID::ShowFeedbackButton,
        .name = "ui.toolbar.show_feedback_button"sv,
        .title = "Show feedback button"sv,
        .description = "Show the button for sending feedback at the end of the toolbar."sv,
        .default_value = true,
        .array_element_type = {},
    },
    {
        .id = ConfigVariableID::UseClientSideWindowDecorations,
        .name = "ui.window.use_client_side_decorations"sv,
        .title = "Use client-side window decorations"sv,
        .description = "Use custom title bar and window controls instead of the system window frame."sv,
        .default_value = true,
        .array_element_type = {},
    },
    {
        .id = ConfigVariableID::VerticalTabsHoverExpandDelay,
        .name = "ui.tabs.vertical_tabs_hover_expand_delay_ms"sv,
        .title = "Vertical tab hover expansion delay"sv,
        .description = "Delay in milliseconds before collapsed vertical tabs begin expanding on hover. Set to 0 to expand immediately."sv,
        .default_value = 100,
        .array_element_type = {},
    },
    {
        .id = ConfigVariableID::VerticalTabsHoverExpandAnimationDuration,
        .name = "ui.tabs.vertical_tabs_hover_expand_animation_duration_ms"sv,
        .title = "Vertical tab hover expansion animation duration"sv,
        .description = "Duration in milliseconds of the vertical tab hover expansion animation. Set to 0 to disable the animation."sv,
        .default_value = 100,
        .array_element_type = {},
    },
    {
        .id = ConfigVariableID::MaximumDiskCacheSize,
        .name = "network.http_cache.maximum_size_mb"sv,
        .title = "Maximum disk cache size"sv,
        .description = "Limit the space used for the HTTP disk cache, in MiB."sv,
        .default_value = HTTP::DEFAULT_MAXIMUM_DISK_CACHE_SIZE / MiB,
        .array_element_type = {},
    },
    {
        .id = ConfigVariableID::MaximumConnectionsPerDownload,
        .name = "downloads.maximum_connections_per_download"sv,
        .title = "Maximum connections per download"sv,
        .description = "Download a file over up to this many parallel connections when the server supports byte ranges. Set to 1 to always download over a single connection."sv,
        .default_value = 4,
        .array_element_type = {},
    },
    {
        .id = ConfigVariableID::SplitDownloadsWithoutValidators,
        .name = "downloads.split_without_validators"sv,
        .title = "Split downloads without server validators"sv,
        .description = "Allow multi-connection downloads even when the server sends no ETag or Last-Modified header, without which the browser cannot verify that every connection is being served the same file."sv,
        .default_value = false,
        .array_element_type = {},
    },
    {
        .id = ConfigVariableID::RestartStalledConnections,
        .name = "downloads.restart_stalled_connections"sv,
        .title = "Restart stalled download connections"sv,
        .description = "When one connection of a multi-connection download stops receiving data, drop it and request the rest of its byte range over a new connection."sv,
        .default_value = true,
        .array_element_type = {},
    },
    {
        .id = ConfigVariableID::DisableHighDynamicRangeSurfaces,
        .name = "debug.compositor.disable_high_dynamic_range_surfaces"sv,
        .title = "Disable HDR surfaces"sv,
        .description = "Draw HDR content into the page tone-mapped to SDR, instead of letting the window server show it in high dynamic range."sv,
        .default_value = false,
        .array_element_type = {},
    },
    {
        .id = ConfigVariableID::AllowUnsignedExtensions,
        .name = "extensions.allow_unsigned"sv,
        .title = "Allow unsigned extensions"sv,
        .description = "You’ll need to confirm each installation. Turning this off disables unsigned extensions."sv,
        .default_value = false,
        .array_element_type = {},
    },
    {
        .id = ConfigVariableID::OfferToTrustSelfSignedCertificates,
        .name = "security.certificates.offer_to_trust_self_signed"sv,
        .title = "Offer to trust self-signed certificates"sv,
        .description = "When a site presents a self-signed certificate, ask whether to trust it until Ladybird is closed, instead of refusing to connect. Meant for local and development servers: on a public site, a self-signed certificate may mean someone is intercepting the connection."sv,
        .default_value = false,
        .array_element_type = {},
    },
    {
        .id = ConfigVariableID::OfferToTrustInvalidCertificates,
        .name = "security.certificates.offer_to_trust_invalid"sv,
        .title = "Offer to trust any certificate that fails verification"sv,
        .description = "Also ask for certificates that fail verification for any other reason, such as one that has expired, was issued for another site, or comes from an issuer Ladybird doesn't trust. Any of these may mean someone is intercepting the connection."sv,
        .default_value = false,
        .array_element_type = {},
        .depends_on = ConfigVariableID::OfferToTrustSelfSignedCertificates,
    },
#if defined(AK_OS_MACOS)
    {
        .id = ConfigVariableID::IgnorePointerInBackgroundWindows,
        .name = "ui.window.ignore_pointer_in_background_windows"sv,
        .title = "Ignore the pointer in background windows"sv,
        .description = "Stops background windows showing changes to hovered elements when the cursor moves, and prevents clicks that bring the window forward from activating anything. Disable this to allow interaction with windows in the background."sv,
        .default_value = true,
        .array_element_type = {},
    },
#endif
#if defined(LADYBIRD_HAS_UPDATE_CHECK)
    {
        .id = ConfigVariableID::UpdateCheckInterval,
        .name = "updates.check_interval_minutes"sv,
        .title = "Update check interval"sv,
        .description = "Minutes between update checks after the one at startup, at least 5."sv,
        .default_value = 4 * 60,
        .array_element_type = {},
    },
#endif
} };

ReadonlySpan<ConfigVariableDefinition> config_variable_definitions()
{
    return CONFIG_VARIABLE_DEFINITIONS;
}

ConfigVariableDefinition const& config_variable_definition(ConfigVariableID id)
{
    return config_variable_definitions()[static_cast<size_t>(id)];
}

Optional<ConfigVariableID> config_variable_id_from_name(StringView name)
{
    for (auto const& variable : config_variable_definitions()) {
        if (variable.name == name)
            return variable.id;
    }

    return {};
}

CrashReportSending crash_report_sending_from_string(StringView string)
{
    if (string == "never"sv)
        return CrashReportSending::NeverSend;
    return CrashReportSending::AskMe;
}

StringView crash_report_sending_to_string(CrashReportSending crash_report_sending)
{
    switch (crash_report_sending) {
    case CrashReportSending::AskMe:
        return "ask"sv;
    case CrashReportSending::NeverSend:
        return "never"sv;
    }
    VERIFY_NOT_REACHED();
}

static constexpr StringView show_bookmarks_bar_to_string(ShowBookmarksBar show_bookmarks_bar)
{
    switch (show_bookmarks_bar) {
    case ShowBookmarksBar::Always:
        return "always"sv;
    case ShowBookmarksBar::Never:
        return "never"sv;
    case ShowBookmarksBar::OnHover:
        return "onHover"sv;
    case ShowBookmarksBar::OnNewTabPage:
        return "onNewTabPage"sv;
    }
    VERIFY_NOT_REACHED();
}

static constexpr Optional<ShowBookmarksBar> bookmarks_bar_position_from_string(StringView show_bookmarks_bar)
{
    if (show_bookmarks_bar == "always"sv)
        return ShowBookmarksBar::Always;
    if (show_bookmarks_bar == "never"sv)
        return ShowBookmarksBar::Never;
    if (show_bookmarks_bar == "onHover"sv)
        return ShowBookmarksBar::OnHover;
    if (show_bookmarks_bar == "onNewTabPage"sv)
        return ShowBookmarksBar::OnNewTabPage;
    return {};
}

static constexpr StringView theme_preference_to_string(ThemePreference preference)
{
    switch (preference) {
    case ThemePreference::System:
        return "system"sv;
    case ThemePreference::Light:
        return "light"sv;
    case ThemePreference::Dark:
        return "dark"sv;
    }
    VERIFY_NOT_REACHED();
}

static constexpr Optional<ThemePreference> theme_preference_from_string(StringView preference)
{
    if (preference == "system"sv)
        return ThemePreference::System;
    if (preference == "light"sv)
        return ThemePreference::Light;
    if (preference == "dark"sv)
        return ThemePreference::Dark;
    return {};
}

static constexpr StringView color_theme_to_string(ColorTheme theme)
{
    switch (theme) {
#define __ENUMERATE_COLOR_THEME(name, string) \
    case ColorTheme::name:                    \
        return string##sv;
        ENUMERATE_COLOR_THEMES(__ENUMERATE_COLOR_THEME)
#undef __ENUMERATE_COLOR_THEME
    }
    VERIFY_NOT_REACHED();
}

static constexpr Optional<ColorTheme> color_theme_from_string(StringView theme)
{
#define __ENUMERATE_COLOR_THEME(name, string) \
    if (theme == string##sv)                  \
        return ColorTheme::name;
    ENUMERATE_COLOR_THEMES(__ENUMERATE_COLOR_THEME)
#undef __ENUMERATE_COLOR_THEME
    return {};
}

static constexpr StringView horizontal_tab_min_width_preset_to_string(HorizontalTabMinWidthPreset preset)
{
    switch (preset) {
    case HorizontalTabMinWidthPreset::Small:
        return "small"sv;
    case HorizontalTabMinWidthPreset::Medium:
        return "medium"sv;
    case HorizontalTabMinWidthPreset::Large:
        return "large"sv;
    }
    VERIFY_NOT_REACHED();
}

static constexpr Optional<HorizontalTabMinWidthPreset> horizontal_tab_min_width_preset_from_string(StringView name)
{
    if (name == "small"sv)
        return HorizontalTabMinWidthPreset::Small;
    if (name == "medium"sv)
        return HorizontalTabMinWidthPreset::Medium;
    if (name == "large"sv)
        return HorizontalTabMinWidthPreset::Large;
    return {};
}

static constexpr StringView vertical_tabs_position_to_string(VerticalTabsPosition position)
{
    switch (position) {
    case VerticalTabsPosition::Left:
        return "left"sv;
    case VerticalTabsPosition::Right:
        return "right"sv;
    }
    VERIFY_NOT_REACHED();
}

static constexpr Optional<VerticalTabsPosition> vertical_tabs_position_from_string(StringView position)
{
    if (position == "left"sv)
        return VerticalTabsPosition::Left;
    if (position == "right"sv)
        return VerticalTabsPosition::Right;
    return {};
}

static constexpr StringView tab_bar_position_to_string(TabBarPosition position)
{
    switch (position) {
    case TabBarPosition::Top: return "top"sv;
    case TabBarPosition::Bottom: return "bottom"sv;
    case TabBarPosition::Left: return "left"sv;
    case TabBarPosition::Right: return "right"sv;
    }
    VERIFY_NOT_REACHED();
}

static constexpr Optional<TabBarPosition> tab_bar_position_from_string(StringView position)
{
    if (position == "top"sv) return TabBarPosition::Top;
    if (position == "bottom"sv) return TabBarPosition::Bottom;
    if (position == "left"sv) return TabBarPosition::Left;
    if (position == "right"sv) return TabBarPosition::Right;
    return {};
}

static constexpr Optional<TabCloseButtonPolicy> tab_close_button_policy_from_string(StringView value)
{
    if (value == "selected-or-hover"sv) return TabCloseButtonPolicy::SelectedOrHover;
    if (value == "always"sv) return TabCloseButtonPolicy::Always;
    return {};
}

static constexpr StringView tab_close_button_policy_to_string(TabCloseButtonPolicy value)
{
    switch (value) {
    case TabCloseButtonPolicy::SelectedOrHover: return "selected-or-hover"sv;
    case TabCloseButtonPolicy::Always: return "always"sv;
    }
    VERIFY_NOT_REACHED();
}

static constexpr Optional<TabCloseButtonSide> tab_close_button_side_from_string(StringView value)
{
    if (value == "left"sv) return TabCloseButtonSide::Left;
    if (value == "right"sv) return TabCloseButtonSide::Right;
    return {};
}

static constexpr Optional<TabAudioPolicy> tab_audio_policy_from_string(StringView value)
{
    if (value == "play-all"sv) return TabAudioPolicy::PlayAll;
    if (value == "only-active"sv) return TabAudioPolicy::OnlyActive;
    if (value == "prioritize-active"sv) return TabAudioPolicy::PrioritizeActive;
    return {};
}

static constexpr StringView tab_audio_policy_to_string(TabAudioPolicy value)
{
    switch (value) {
    case TabAudioPolicy::PlayAll: return "play-all"sv;
    case TabAudioPolicy::OnlyActive: return "only-active"sv;
    case TabAudioPolicy::PrioritizeActive: return "prioritize-active"sv;
    }
    VERIFY_NOT_REACHED();
}

static constexpr Optional<TabCycleOrder> tab_cycle_order_from_string(StringView value)
{
    if (value == "tab-order"sv) return TabCycleOrder::TabOrder;
    if (value == "recently-used"sv) return TabCycleOrder::RecentlyUsed;
    return {};
}

static constexpr StringView tab_cycle_order_to_string(TabCycleOrder value)
{
    return value == TabCycleOrder::TabOrder ? "tab-order"sv : "recently-used"sv;
}

static constexpr Optional<TabCyclerPresentation> tab_cycler_presentation_from_string(StringView value)
{
    if (value == "list"sv) return TabCyclerPresentation::List;
    if (value == "thumbnails"sv) return TabCyclerPresentation::Thumbnails;
    if (value == "album-cover"sv) return TabCyclerPresentation::AlbumCover;
    return {};
}

static constexpr StringView tab_cycler_presentation_to_string(TabCyclerPresentation value)
{
    if (value == TabCyclerPresentation::AlbumCover) return "album-cover"sv;
    return value == TabCyclerPresentation::List ? "list"sv : "thumbnails"sv;
}

static constexpr Optional<TabLoadPolicy> tab_load_policy_from_string(StringView value)
{
    if (value == "on-open"sv) return TabLoadPolicy::OnOpen;
    if (value == "on-focus"sv) return TabLoadPolicy::OnFocus;
    if (value == "after-threshold"sv) return TabLoadPolicy::AfterThreshold;
    return {};
}

static constexpr StringView tab_load_policy_to_string(TabLoadPolicy value)
{
    if (value == TabLoadPolicy::AfterThreshold) return "after-threshold"sv;
    if (value == TabLoadPolicy::OnFocus) return "on-focus"sv;
    return "on-open"sv;
}

static constexpr Optional<TabLoadProgressMode> tab_load_progress_mode_from_string(StringView value)
{
    if (value == "favicon-spinner"sv) return TabLoadProgressMode::FaviconSpinner;
    if (value == "progress-bar"sv) return TabLoadProgressMode::ProgressBar;
    if (value == "favicon-progress"sv) return TabLoadProgressMode::FaviconProgress;
    if (value == "none"sv) return TabLoadProgressMode::None;
    return {};
}

static constexpr StringView tab_load_progress_mode_to_string(TabLoadProgressMode value)
{
    switch (value) {
    case TabLoadProgressMode::FaviconSpinner: return "favicon-spinner"sv;
    case TabLoadProgressMode::ProgressBar: return "progress-bar"sv;
    case TabLoadProgressMode::FaviconProgress: return "favicon-progress"sv;
    case TabLoadProgressMode::None: return "none"sv;
    }
    VERIFY_NOT_REACHED();
}

static constexpr Optional<TabUnreadIndicatorStyle> tab_unread_indicator_style_from_string(StringView value)
{
    if (value == "dot"sv) return TabUnreadIndicatorStyle::Dot;
    if (value == "corner"sv) return TabUnreadIndicatorStyle::Corner;
    if (value == "underline"sv) return TabUnreadIndicatorStyle::Underline;
    return {};
}

static constexpr StringView tab_unread_indicator_style_to_string(TabUnreadIndicatorStyle value)
{
    switch (value) {
    case TabUnreadIndicatorStyle::Dot: return "dot"sv;
    case TabUnreadIndicatorStyle::Corner: return "corner"sv;
    case TabUnreadIndicatorStyle::Underline: return "underline"sv;
    }
    VERIFY_NOT_REACHED();
}

static constexpr StringView tab_close_button_side_to_string(TabCloseButtonSide value)
{
    return value == TabCloseButtonSide::Left ? "left"sv : "right"sv;
}

static constexpr Optional<CloseTabActivationPolicy> close_tab_activation_policy_from_string(StringView value)
{
    if (value == "right-in-tab-order"sv) return CloseTabActivationPolicy::RightInTabOrder;
    if (value == "recently-used"sv) return CloseTabActivationPolicy::RecentlyUsed;
    if (value == "left-in-tab-order"sv) return CloseTabActivationPolicy::LeftInTabOrder;
    return {};
}

static constexpr StringView close_tab_activation_policy_to_string(CloseTabActivationPolicy value)
{
    switch (value) {
    case CloseTabActivationPolicy::RightInTabOrder: return "right-in-tab-order"sv;
    case CloseTabActivationPolicy::RecentlyUsed: return "recently-used"sv;
    case CloseTabActivationPolicy::LeftInTabOrder: return "left-in-tab-order"sv;
    }
    VERIFY_NOT_REACHED();
}

static constexpr Optional<NewTabPosition> new_tab_position_from_string(StringView value)
{
    if (value == "after-related"sv) return NewTabPosition::AfterRelated;
    if (value == "after-active"sv) return NewTabPosition::AfterActive;
    if (value == "last"sv) return NewTabPosition::Last;
    if (value == "stack-related"sv) return NewTabPosition::StackRelated;
    return {};
}

static constexpr StringView new_tab_position_to_string(NewTabPosition value)
{
    switch (value) {
    case NewTabPosition::AfterRelated: return "after-related"sv;
    case NewTabPosition::AfterActive: return "after-active"sv;
    case NewTabPosition::Last: return "last"sv;
    case NewTabPosition::StackRelated: return "stack-related"sv;
    }
    VERIFY_NOT_REACHED();
}

static constexpr Optional<DuplicateTabPosition> duplicate_tab_position_from_string(StringView value)
{
    if (value == "next-to-original"sv) return DuplicateTabPosition::NextToOriginal;
    if (value == "last"sv) return DuplicateTabPosition::Last;
    return {};
}

static constexpr StringView duplicate_tab_position_to_string(DuplicateTabPosition value)
{
    return value == DuplicateTabPosition::NextToOriginal ? "next-to-original"sv : "last"sv;
}

static constexpr Optional<LeafDoubleClickAction> leaf_double_click_action_from_string(StringView value)
{
    if (value == "rename"sv) return LeafDoubleClickAction::Rename;
    if (value == "close"sv) return LeafDoubleClickAction::Close;
    if (value == "ignore"sv) return LeafDoubleClickAction::Ignore;
    return {};
}

static constexpr StringView leaf_double_click_action_to_string(LeafDoubleClickAction value)
{
    switch (value) {
    case LeafDoubleClickAction::Rename: return "rename"sv;
    case LeafDoubleClickAction::Close: return "close"sv;
    case LeafDoubleClickAction::Ignore: return "ignore"sv;
    }
    VERIFY_NOT_REACHED();
}

static constexpr Optional<HorizontalTabAlignment> horizontal_tab_alignment_from_string(StringView value)
{
    if (value == "left"sv)
        return HorizontalTabAlignment::Left;
    if (value == "center"sv)
        return HorizontalTabAlignment::Center;
    if (value == "right"sv)
        return HorizontalTabAlignment::Right;
    return {};
}

static constexpr StringView horizontal_tab_alignment_to_string(HorizontalTabAlignment value)
{
    switch (value) {
    case HorizontalTabAlignment::Left:
        return "left"sv;
    case HorizontalTabAlignment::Center:
        return "center"sv;
    case HorizontalTabAlignment::Right:
        return "right"sv;
    }
    VERIFY_NOT_REACHED();
}

static constexpr Optional<TabOverflowMode> tab_overflow_mode_from_string(StringView value)
{
    if (value == "shrink-then-scroll"sv) return TabOverflowMode::ShrinkThenScroll;
    if (value == "fixed-width-scroll"sv) return TabOverflowMode::FixedWidthScroll;
    return {};
}

static constexpr StringView tab_overflow_mode_to_string(TabOverflowMode value)
{
    return value == TabOverflowMode::ShrinkThenScroll ? "shrink-then-scroll"sv : "fixed-width-scroll"sv;
}

static constexpr Optional<StartupMode> startup_mode_from_string(StringView value)
{
    if (value == "last-session"sv) return StartupMode::LastSession;
    if (value == "homepage"sv) return StartupMode::Homepage;
    if (value == "start-page"sv) return StartupMode::StartPage;
    if (value == "specific-pages"sv) return StartupMode::SpecificPages;
    return {};
}

static constexpr StringView startup_mode_to_string(StartupMode value)
{
    switch (value) {
    case StartupMode::LastSession: return "last-session"sv;
    case StartupMode::Homepage: return "homepage"sv;
    case StartupMode::StartPage: return "start-page"sv;
    case StartupMode::SpecificPages: return "specific-pages"sv;
    }
    VERIFY_NOT_REACHED();
}

template<typename IsKnownKey>
static JsonObject copy_unknown_settings_members(JsonObject const& object, IsKnownKey is_known_key)
{
    JsonObject unknown;
    object.for_each_member([&](auto const& name, JsonValue const& value) {
        if (!is_known_key(name))
            unknown.set(name, value);
    });
    return unknown;
}

static bool is_known_appearance_key(StringView key)
{
    return key.is_one_of(SHOW_ALL_TABS_BUTTON_KEY, SHOW_SIDEBAR_BUTTON_KEY, SHOW_HOME_BUTTON_KEY, ALWAYS_SHOW_SCROLLBARS_KEY,
        "vsync"sv, "fpsCap"sv, "videoFrameGeneration"sv, VIDEO_UPSCALING_KEY, CANVAS_UPSCALING_KEY, SHOW_MENU_BAR_KEY, SHOW_BOOKMARKS_BAR_KEY, INTERFACE_THEME_KEY, WEBSITE_COLOR_SCHEME_KEY,
        COLOR_THEME_KEY, REDUCED_EMOJIS_KEY, BOOKMARKS_BAR_ONLY_ON_NEW_TAB_KEY, UI_DENSITY_KEY, COMPACT_TAB_TITLES_KEY, BROWSER_FONT_FAMILY_KEY, BROWSER_FONT_SIZE_KEY, CHROME_ROUNDNESS_KEY, SPECIFY_EDGE_HARDNESS_KEY, MAC_WINDOW_CONTROL_STYLE_KEY, MAC_WINDOW_CONTROLS_ON_LEFT_KEY, LOW_MOTION_KEY, BRAND_BAND_BELOW_TABS_KEY, SHOW_STATUS_BAR_KEY, NEW_TAB_BACKGROUND_KEY);
}

static bool is_known_customization_site_key(StringView key)
{
    return key.is_one_of(CUSTOMIZATION_DISABLED_SCRIPT_SITES_KEY, CUSTOMIZATION_DISABLED_STYLE_SITES_KEY);
}

static bool is_known_tab_settings_key(StringView key)
{
    return key.is_one_of(HORIZONTAL_TAB_MIN_WIDTH_PRESET_KEY, EXTENSION_SIDE_PANEL_WIDTH_KEY, KEEP_SPARE_WEB_CONTENT_PROCESS_KEY,
        TAB_PROCESSES_KEY, DISCARD_HIDDEN_TABS_AFTER_MINUTES_KEY, TAB_BAR_POSITION_KEY, TABS_ON_TOP_KEY, SHOW_TAB_CLOSE_BUTTON_KEY, RESERVE_TAB_CLOSE_SPACE_KEY, TAB_CLOSE_BUTTON_POLICY_KEY,
        TAB_CLOSE_BUTTON_SIDE_KEY, TAB_OVERFLOW_MODE_KEY, ACTIVE_TAB_MINIMUM_WIDTH_KEY, COMPACT_TAB_STYLE_KEY,
        STACKING_ENABLED_KEY, STACKING_DROP_DELAY_MS_KEY, OPEN_NEW_TABS_IN_CURRENT_STACK_KEY,
        ACTIVATE_RELATED_TAB_ON_CLOSE_KEY, CLOSE_TAB_ACTIVATION_POLICY_KEY, FOCUS_PAGE_ON_NEW_TAB_KEY,
        NEW_TAB_POSITION_KEY, DUPLICATE_TAB_POSITION_KEY, OPEN_LINKS_IN_BACKGROUND_KEY, KEEP_WINDOW_OPEN_ON_LAST_TAB_KEY,
        TAB_LOAD_POLICY_KEY, TAB_LOAD_THRESHOLD_KEY,
        CONFIRM_CLOSE_TABS_KEY, CONFIRM_CLOSE_TAB_THRESHOLD_KEY, LEAF_DOUBLE_CLICK_ACTION_KEY, INLINE_ADDRESS_EDITING_KEY,
        VERTICAL_TABS_ENABLED_KEY, VERTICAL_TABS_EXPANDED_KEY, VERTICAL_TABS_EXPAND_ON_HOVER_KEY, OPEN_SETTINGS_IN_NEW_WINDOW_KEY,
        VERTICAL_TABS_POSITION_KEY, VERTICAL_TABS_EXPANDED_WIDTH_KEY, EVERYTHING_IN_SIDEBAR_KEY,
        TAB_STACK_PRESENTATION_KEY, AUTOMATIC_HIBERNATION_ENABLED_KEY, AUTOMATIC_HIBERNATION_TIMEOUT_MINUTES_KEY,
        HIBERNATION_SITE_EXCLUSIONS_KEY, REMOVE_TAB_SPACING_MAXIMIZED_KEY, ALIGN_NEXT_CLOSE_BUTTON_KEY,
        AUTO_OPEN_STACK_EDITOR_KEY, SHOW_TAB_PREVIEW_POPUP_KEY, SHOW_TAB_THUMBNAILS_KEY, TAB_THUMBNAIL_HEIGHT_KEY, SHOW_TAB_MEMORY_USAGE_KEY,
        DIM_HIBERNATED_TABS_KEY, DETECT_PAGE_TITLE_NOTIFICATIONS_KEY, SHOW_UNREAD_INDICATORS_KEY, UNREAD_INDICATOR_STYLE_KEY, INACTIVE_TAB_DAYS_KEY,
        LOAD_PROGRESS_MODE_KEY, CYCLE_ORDER_KEY, SHOW_TAB_CYCLER_KEY, CYCLER_PRESENTATION_KEY,
        SWITCH_TABS_BY_SCROLLING_KEY, MINIMIZE_ACTIVE_TAB_KEY, TAB_SELECTION_ENABLED_KEY,
        INCLUDE_ACTIVE_TAB_IN_INITIAL_SELECTION_KEY, AUDIO_POLICY_KEY, TILING_ENABLED_KEY, SHOW_TITLE_BAR_ON_EACH_TILE_KEY, HIDE_PINNED_TAB_TITLES_KEY);
}

static Optional<NewTabPageMode> new_tab_page_mode_from_string(StringView value)
{
    if (value == "dashboard"sv) return NewTabPageMode::Dashboard;
    if (value == "homepage"sv) return NewTabPageMode::Homepage;
    if (value == "blank"sv) return NewTabPageMode::Blank;
    if (value == "specific"sv) return NewTabPageMode::Specific;
    return {};
}

static StringView new_tab_page_mode_to_string(NewTabPageMode value)
{
    switch (value) {
    case NewTabPageMode::Dashboard: return "dashboard"sv;
    case NewTabPageMode::Homepage: return "homepage"sv;
    case NewTabPageMode::Blank: return "blank"sv;
    case NewTabPageMode::Specific: return "specific"sv;
    }
    VERIFY_NOT_REACHED();
}

static bool is_known_startup_key(StringView key)
{
    return key.is_one_of(STARTUP_MODE_KEY, HOMEPAGE_URL_KEY, START_PAGE_URL_KEY,
        STARTUP_URLS_KEY, LAZY_RESTORE_TABS_KEY, NEW_TAB_PAGE_MODE_KEY, SPECIFIC_NEW_TAB_PAGE_URL_KEY);
}

static URL::URL default_startup_url()
{
    return URL::Parser::basic_parse("about:newtab"sv).release_value();
}

static URL::URL effective_new_tab_page_url(StartupSettings const& startup)
{
    switch (startup.new_tab_page_mode) {
    case NewTabPageMode::Dashboard:
        return default_startup_url();
    case NewTabPageMode::Homepage:
        return startup.homepage_url;
    case NewTabPageMode::Blank:
        return URL::about_blank();
    case NewTabPageMode::Specific:
        return startup.specific_new_tab_page_url;
    }
    VERIFY_NOT_REACHED();
}

static bool startup_url_is_acceptable(URL::URL const& url)
{
    return !url.serialize().is_empty() && url.serialize().bytes().size() <= MAX_STARTUP_URL_BYTES;
}

static void normalize_tab_settings(TabSettings& tabs, TabSettings const& previous)
{
    bool const canonical_position_changed = tabs.tab_bar_position != previous.tab_bar_position;
    bool const legacy_position_changed = tabs.vertical_tabs_enabled != previous.vertical_tabs_enabled
        || tabs.vertical_tabs_position != previous.vertical_tabs_position
        || tabs.everything_in_sidebar != previous.everything_in_sidebar;
    if (canonical_position_changed) {
        // Explicitly selecting a non-sidebar position exits the unified-sidebar mode even when
        // the caller copied the old setting and did not clear this legacy alias itself.
        if (tabs.tab_bar_position != TabBarPosition::Left)
            tabs.everything_in_sidebar = false;
    } else if (legacy_position_changed) {
        if (tabs.everything_in_sidebar)
            tabs.tab_bar_position = TabBarPosition::Left;
        else if (tabs.vertical_tabs_enabled)
            tabs.tab_bar_position = tabs.vertical_tabs_position == VerticalTabsPosition::Left ? TabBarPosition::Left : TabBarPosition::Right;
        else
            tabs.tab_bar_position = TabBarPosition::Top;
    }

    tabs.active_tab_minimum_width = clamp(tabs.active_tab_minimum_width, static_cast<u16>(60), static_cast<u16>(480));
    tabs.maximum_tab_width = clamp(tabs.maximum_tab_width, static_cast<u16>(72), static_cast<u16>(1200));
    tabs.stacking_drop_delay_ms = clamp(tabs.stacking_drop_delay_ms, static_cast<u16>(100), static_cast<u16>(2000));
    tabs.tab_load_threshold = max(tabs.tab_load_threshold, static_cast<u16>(1));
    tabs.confirm_close_tab_threshold = clamp(tabs.confirm_close_tab_threshold, static_cast<u16>(1), static_cast<u16>(9999));
    if (tabs.everything_in_sidebar) {
        tabs.tab_bar_position = TabBarPosition::Left;
        tabs.vertical_tabs_enabled = true;
        tabs.vertical_tabs_position = VerticalTabsPosition::Left;
        return;
    }
    switch (tabs.tab_bar_position) {
    case TabBarPosition::Top:
    case TabBarPosition::Bottom:
        tabs.vertical_tabs_enabled = false;
        break;
    case TabBarPosition::Left:
        tabs.vertical_tabs_enabled = true;
        tabs.vertical_tabs_position = VerticalTabsPosition::Left;
        break;
    case TabBarPosition::Right:
        tabs.vertical_tabs_enabled = true;
        tabs.vertical_tabs_position = VerticalTabsPosition::Right;
        break;
    }
}

static constexpr StringView tab_processes_to_string(TabProcesses tab_processes)
{
    switch (tab_processes) {
    case TabProcesses::PerTab:
        return "perTab"sv;
    case TabProcesses::PerOrigin:
        return "perOrigin"sv;
    case TabProcesses::PerSite:
        return "perSite"sv;
    case TabProcesses::PerTabWithoutSiteIsolation:
        break;
    }
    VERIFY_NOT_REACHED();
}

static constexpr Optional<TabProcesses> tab_processes_from_string(StringView tab_processes)
{
    if (tab_processes == "perTab"sv)
        return TabProcesses::PerTab;
    if (tab_processes == "perOrigin"sv)
        return TabProcesses::PerOrigin;
    if (tab_processes == "perSite"sv)
        return TabProcesses::PerSite;
    return {};
}

static bool json_value_matches_type(JsonValue const& value, JsonValue::Type type)
{
    switch (type) {
    case JsonValue::Type::Null:
        return value.is_null();
    case JsonValue::Type::Bool:
        return value.is_bool();
    case JsonValue::Type::Number:
        return value.is_number();
    case JsonValue::Type::String:
        return value.is_string();
    case JsonValue::Type::Array:
        return value.is_array();
    case JsonValue::Type::Object:
        return value.is_object();
    }

    VERIFY_NOT_REACHED();
}

static bool json_array_contains_only_type(JsonArray const& array, JsonValue::Type type)
{
    bool contains_only_type = true;

    array.for_each([&](JsonValue const& value) {
        if (!json_value_matches_type(value, type))
            contains_only_type = false;
    });

    return contains_only_type;
}

static bool config_variable_value_is_valid(ConfigVariableDefinition const& variable, JsonValue const& value)
{
    if (!json_value_matches_type(value, variable.default_value.type()))
        return false;

    if (variable.id == ConfigVariableID::VerticalTabsHoverExpandDelay || variable.id == ConfigVariableID::VerticalTabsHoverExpandAnimationDuration) {
        auto milliseconds = value.get_int();
        return milliseconds.has_value() && *milliseconds >= 0 && value.get_double_with_precision_loss().value() == *milliseconds;
    }

#if defined(LADYBIRD_HAS_UPDATE_CHECK)
    if (variable.id == ConfigVariableID::UpdateCheckInterval) {
        auto minutes = value.get_integer<u32>();
        return minutes.has_value() && *minutes >= 5 && value.get_double_with_precision_loss() == minutes;
    }
#endif

    if (variable.id == ConfigVariableID::MaximumDiskCacheSize) {
        auto size = value.get_integer<u64>();
        return size.has_value() && *size > 0 && *size <= NumericLimits<i64>::max() / MiB
            && value.get_double_with_precision_loss() == size;
    }

    if (variable.default_value.is_array() && variable.array_element_type.has_value())
        return json_array_contains_only_type(value.as_array(), *variable.array_element_type);

    return true;
}

void Settings::load_from_json(JsonValue const& json_value)
{
    auto const& json = json_value.as_object();
    m_last_open_directory = json.get_string("lastOpenDirectory"sv).value_or(String {}).to_byte_string();
    m_first_run_complete = json.get_bool(FIRST_RUN_COMPLETE_KEY).value_or(false);

    if (auto window_settings = json.get(WINDOW_SETTINGS_KEY); window_settings.has_value())
        m_window_settings = parse_window_settings(*window_settings);

    if (auto new_tab_page_url = json.get_string(NEW_TAB_PAGE_URL_KEY); new_tab_page_url.has_value()) {
        if (auto parsed_new_tab_page_url = URL::Parser::basic_parse(*new_tab_page_url); parsed_new_tab_page_url.has_value())
            m_new_tab_page_url = parsed_new_tab_page_url.release_value();
    }

    // A missing key follows the full-restore default; an explicit stored false still disables restore.
    auto legacy_restore_previous_session = json.get_bool(RESTORE_PREVIOUS_SESSION_KEY).value_or(true);
    m_restore_previous_session = legacy_restore_previous_session;

    if (auto startup = json.get(STARTUP_SETTINGS_KEY); startup.has_value()) {
        if (startup->is_object())
            m_startup_extension_fields = copy_unknown_settings_members(startup->as_object(), is_known_startup_key);
        auto fallback = m_startup_settings;
        fallback.homepage_url = m_new_tab_page_url;
        fallback.start_page_url = m_new_tab_page_url;
        if (m_new_tab_page_url == URL::about_blank()) {
            fallback.new_tab_page_mode = NewTabPageMode::Blank;
        } else if (m_new_tab_page_url == default_startup_url()) {
            fallback.new_tab_page_mode = NewTabPageMode::Dashboard;
        } else {
            fallback.new_tab_page_mode = NewTabPageMode::Specific;
            fallback.specific_new_tab_page_url = m_new_tab_page_url;
        }
        m_startup_settings = parse_startup_settings(*startup, move(fallback));
        bool has_valid_mode = false;
        if (startup->is_object()) {
            if (auto mode = startup->as_object().get_string(STARTUP_MODE_KEY); mode.has_value())
                has_valid_mode = startup_mode_from_string(*mode).has_value();
        }
        if (!has_valid_mode)
            m_startup_settings.mode = legacy_restore_previous_session ? StartupMode::LastSession : StartupMode::StartPage;
    } else {
        m_startup_settings.mode = legacy_restore_previous_session ? StartupMode::LastSession : StartupMode::StartPage;
        m_startup_settings.homepage_url = m_new_tab_page_url;
        m_startup_settings.start_page_url = m_new_tab_page_url;
        if (m_new_tab_page_url == URL::about_blank()) {
            m_startup_settings.new_tab_page_mode = NewTabPageMode::Blank;
        } else if (m_new_tab_page_url == default_startup_url()) {
            m_startup_settings.new_tab_page_mode = NewTabPageMode::Dashboard;
        } else {
            m_startup_settings.new_tab_page_mode = NewTabPageMode::Specific;
            m_startup_settings.specific_new_tab_page_url = m_new_tab_page_url;
        }
    }
    m_new_tab_page_url = effective_new_tab_page_url(m_startup_settings);
    m_restore_previous_session = m_startup_settings.mode == StartupMode::LastSession;

    if (auto languages = json.get(LANGUAGES_KEY); languages.has_value())
        m_languages = parse_json_languages(*languages);

    m_translation_prefers_higher_quality = json.get_bool(TRANSLATION_PREFERS_HIGHER_QUALITY_KEY).value_or(false);

    if (auto appearance = json.get_object(APPEARANCE_KEY); appearance.has_value()) {
        m_appearance = parse_appearance(JsonValue { *appearance });
        m_appearance_extension_fields = copy_unknown_settings_members(*appearance, is_known_appearance_key);
    }

    if (auto content_settings = json.get(CONTENT_SETTINGS_KEY); content_settings.has_value())
        m_content_settings = parse_content_settings(*content_settings);

    if (auto tab_settings = json.get_object(TAB_SETTINGS_KEY); tab_settings.has_value()) {
        m_tab_settings = parse_tab_settings(JsonValue { *tab_settings });
        m_tab_settings_extension_fields = copy_unknown_settings_members(*tab_settings, is_known_tab_settings_key);
    }

    if (auto gesture_settings = json.get(GESTURE_SETTINGS_KEY); gesture_settings.has_value()) {
        auto serialized_gesture_settings = gesture_settings->serialized();
        auto parsed_gesture_settings = Web::Interaction::decode_gesture_configuration(serialized_gesture_settings);
        if (parsed_gesture_settings.is_error())
            warnln("Invalid stored gesture settings; using defaults: {}", parsed_gesture_settings.error());
        else
            m_gesture_settings = parsed_gesture_settings.release_value();
    }

    if (auto mouse_settings = json.get(MOUSE_SETTINGS_KEY); mouse_settings.has_value()) {
        auto serialized_mouse_settings = mouse_settings->serialized();
        auto parsed_mouse_settings = Web::Interaction::decode_mouse_configuration(serialized_mouse_settings);
        if (parsed_mouse_settings.is_error())
            warnln("Invalid stored mouse settings; using defaults: {}", parsed_mouse_settings.error());
        else
            m_mouse_settings = parsed_mouse_settings.release_value();
    }

    if (auto browsing_behavior = json.get(BROWSING_BEHAVIOR_KEY); browsing_behavior.has_value())
        m_browsing_behavior = parse_browsing_behavior(*browsing_behavior);

    if (auto search_engine = json.get_object(SEARCH_ENGINE_KEY); search_engine.has_value()) {
        if (auto removed = search_engine->get_array(SEARCH_ENGINE_REMOVED_BUILTINS_KEY); removed.has_value()) {
            for (auto const& value : removed->values()) {
                if (!value.is_string())
                    continue;
                auto id = value.as_string();
                if (find_builtin_search_engine_by_id(id).has_value())
                    m_removed_builtin_search_engine_ids.set(id);
            }
        }
        if (auto overrides = search_engine->get_array(SEARCH_ENGINE_BUILTIN_OVERRIDES_KEY); overrides.has_value()) {
            HashTable<String> seen_ids;
            HashTable<String> duplicate_ids;
            overrides->for_each([&](JsonValue const& value) {
                if (!value.is_object())
                    return;
                auto id = value.as_object().get_string(SEARCH_ENGINE_ID_KEY);
                if (!id.has_value() || !find_builtin_search_engine_by_id(*id).has_value())
                    return;
                if (seen_ids.contains(*id))
                    duplicate_ids.set(*id);
                else
                    seen_ids.set(*id);
            });
            overrides->for_each([&](JsonValue const& value) {
                auto override_engine = parse_custom_search_engine(value);
                if (!override_engine.has_value())
                    return;
                auto builtin = find_builtin_search_engine_by_id(override_engine->id);
                if (!builtin.has_value() || duplicate_ids.contains(override_engine->id))
                    return;

                override_engine->order = builtin->order;
                override_engine->enabled = value.as_object().get_bool(SEARCH_ENGINE_ENABLED_KEY).value_or(true);
                override_engine->nickname = override_engine->nickname.to_ascii_lowercase();
                if (!is_valid_search_engine_nickname(override_engine->nickname))
                    return;
                auto builtin_engines = effective_builtin_search_engines();
                auto ignored_id = Optional<StringView> { StringView { override_engine->id } };
                if (search_engine_name_is_in_use(override_engine->name, builtin_engines, m_custom_search_engines, ignored_id)
                    || search_engine_nickname_is_in_use(override_engine->nickname, builtin_engines, m_custom_search_engines, m_search_engine_settings, ignored_id))
                    return;
                m_builtin_search_engine_overrides.append(override_engine.release_value());
            });
        }
        if (auto custom_engines = search_engine->get_array(SEARCH_ENGINE_CUSTOM_KEY); custom_engines.has_value()) {
            custom_engines->for_each([&](JsonValue const& engine) {
                auto custom_engine = parse_custom_search_engine(engine);
                if (!custom_engine.has_value() || custom_engine->id.starts_with_bytes("builtin:"sv) || find_search_engine_by_id(custom_engine->id).has_value())
                    return;
                if (any_of(m_custom_search_engines, [&](auto const& existing) { return existing.name.equals_ignoring_ascii_case(custom_engine->name); }))
                    return;
                if (custom_engine->order == 0)
                    custom_engine->order = static_cast<u32>(m_custom_search_engines.size());
                m_custom_search_engines.append(custom_engine.release_value());
            });
        }

        // Newer builtins may overlap names or nicknames that older profiles
        // already assigned to custom engines. Preserve the custom rows and move only
        // those builtin profile views out of the way; the static catalog stays fixed.
        auto builtin_engines = effective_builtin_search_engines();
        for (auto& builtin : builtin_engines) {
            if (!builtin.id.is_one_of("builtin:youtube"sv, "builtin:chatgpt"sv, "builtin:gemini"sv, "builtin:steam"sv, "builtin:wikipedia"sv,
                    "builtin:spotify"sv, "builtin:twitter"sv, "builtin:youtube-music"sv, "builtin:google-images"sv))
                continue;

            auto custom_collision = [&](StringView value) {
                return any_of(m_custom_search_engines, [&](auto const& custom) {
                    return custom.name.equals_ignoring_ascii_case(value) || custom.nickname.equals_ignoring_ascii_case(value);
                });
            };
            auto ignored_id = Optional<StringView> { StringView { builtin.id } };
            if (!custom_collision(builtin.name) && !custom_collision(builtin.nickname))
                continue;

            auto base_name = MUST(String::formatted("{} (built-in)"sv, builtin.name));
            auto candidate_name = base_name;
            for (size_t suffix = 2; custom_collision(candidate_name) || search_engine_name_is_in_use(candidate_name, builtin_engines, m_custom_search_engines, ignored_id) || search_engine_nickname_is_in_use(candidate_name, builtin_engines, m_custom_search_engines, m_search_engine_settings, ignored_id); ++suffix)
                candidate_name = MUST(String::formatted("{} {}"sv, base_name, suffix));
            builtin.name = move(candidate_name);

            auto nickname_base = generated_search_engine_nickname(builtin.name);
            auto candidate_nickname = nickname_base;
            for (size_t suffix = 2; custom_collision(candidate_nickname) || search_engine_name_is_in_use(candidate_nickname, builtin_engines, m_custom_search_engines, ignored_id) || search_engine_nickname_is_in_use(candidate_nickname, builtin_engines, m_custom_search_engines, m_search_engine_settings, ignored_id); ++suffix) {
                auto suffix_text = MUST(String::formatted("-{}"sv, suffix));
                auto max_base_length = 32 - suffix_text.bytes().size();
                auto nickname_base_view = nickname_base.bytes_as_string_view().substring_view(0, min(nickname_base.bytes().size(), max_base_length));
                candidate_nickname = MUST(String::formatted("{}{}"sv, nickname_base_view, suffix_text));
            }
            builtin.nickname = move(candidate_nickname);

            bool replaced_existing_override = false;
            for (auto& override_engine : m_builtin_search_engine_overrides) {
                if (override_engine.id != builtin.id)
                    continue;
                override_engine = builtin;
                replaced_existing_override = true;
                break;
            }
            if (!replaced_existing_override)
                m_builtin_search_engine_overrides.append(builtin);
        }

        auto saved_default_id = search_engine->get("defaultEngineId"sv);
        if (saved_default_id.has_value() && saved_default_id->is_null()) {
            m_search_engine_settings.engine.clear();
        } else if (saved_default_id.has_value() && saved_default_id->is_string()) {
            auto selected = find_search_engine_by_id(saved_default_id->as_string());
            if (selected.has_value() && selected->enabled)
                m_search_engine_settings.engine = selected;
            else
                m_search_engine_settings.engine = first_enabled_builtin_search_engine();
        } else {
            auto selected_engine = search_engine->get(SEARCH_ENGINE_SELECTION_KEY);
            auto search_engine_name = selected_engine.has_value()
                ? search_engine->get_string(SEARCH_ENGINE_SELECTION_KEY)
                : search_engine->get_string(SEARCH_ENGINE_NAME_KEY);
            if (search_engine_name.has_value()) {
                auto selected = find_search_engine_by_name(*search_engine_name);
                m_search_engine_settings.engine = selected.has_value() && selected->enabled ? selected : first_enabled_builtin_search_engine();
            }
        }
        if (auto id = search_engine->get_string(SEARCH_ENGINE_PRIVATE_ID_KEY); id.has_value() && find_enabled_search_engine_by_id(*id).has_value())
            m_search_engine_settings.private_engine_id = *id;
        if (auto id = search_engine->get_string(SEARCH_ENGINE_LAST_SELECTED_ID_KEY); id.has_value() && find_enabled_search_engine_by_id(*id).has_value())
            m_search_engine_settings.last_selected_engine_id = *id;
        if (auto id = search_engine->get_string(SEARCH_ENGINE_IMAGE_ID_KEY); id.has_value()) {
            auto image_engine = find_enabled_search_engine_by_id(*id);
            if (image_engine.has_value() && image_engine->image_search.has_value())
                m_search_engine_settings.image_engine_id = *id;
        }
        m_search_engine_settings.address_search_enabled = search_engine->get_bool(SEARCH_ADDRESS_ENABLED_KEY).value_or(true);
        m_search_engine_settings.address_suggestions_enabled = search_engine->get_bool(SEARCH_ADDRESS_SUGGESTIONS_KEY).value_or(search_engine->get_bool(SEARCH_SUGGESTIONS_ENABLED_KEY).value_or(false));
        m_search_engine_settings.direct_site_suggestions_enabled = search_engine->get_bool(SEARCH_DIRECT_SITE_SUGGESTIONS_KEY).value_or(true);
        m_search_engine_settings.search_field_suggestions_enabled = search_engine->get_bool(SEARCH_FIELD_SUGGESTIONS_KEY).value_or(false);
        m_search_engine_settings.search_suggestions_require_nickname = search_engine->get_bool(SEARCH_SUGGESTIONS_NICKNAME_KEY).value_or(false);
        m_search_engine_settings.search_field_enabled = search_engine->get_bool(SEARCH_FIELD_ENABLED_KEY).value_or(false);
        m_search_engine_settings.search_field_is_button = search_engine->get_bool(SEARCH_FIELD_BUTTON_KEY).value_or(false);
        m_search_engine_settings.show_engine_nickname = search_engine->get_bool(SEARCH_SHOW_NICKNAME_KEY).value_or(true);
        m_search_engine_settings.always_search_in_new_tab = search_engine->get_bool(SEARCH_ALWAYS_NEW_TAB_KEY).value_or(false);
        m_search_engine_settings.show_engine_icon = search_engine->get_bool(SEARCH_SHOW_ICON_KEY).value_or(true);
        m_search_engine_settings.search_field_on_dashboard = search_engine->get_bool(SEARCH_DASHBOARD_FIELD_KEY).value_or(true);
        m_search_engine_settings.keep_last_selected_engine = search_engine->get_bool(SEARCH_KEEP_LAST_ENGINE_KEY).value_or(true);
        m_search_engine_settings.retain_typed_search_text = search_engine->get_bool(SEARCH_RETAIN_TEXT_KEY).value_or(false);
        m_search_engine_settings.search_selection_in_background = search_engine->get_bool(SEARCH_SELECTION_BACKGROUND_KEY).value_or(false);
        m_search_engine_settings.bookmarks_shortcut.enabled = search_engine->get_bool(SEARCH_LOCAL_BOOKMARKS_ENABLED_KEY).value_or(true);
        m_search_engine_settings.bookmarks_shortcut.nickname = search_engine->get_string(SEARCH_LOCAL_BOOKMARKS_NICKNAME_KEY).value_or("bookmarks"_string);
        m_search_engine_settings.history_shortcut.enabled = search_engine->get_bool(SEARCH_LOCAL_HISTORY_ENABLED_KEY).value_or(true);
        m_search_engine_settings.history_shortcut.nickname = search_engine->get_string(SEARCH_LOCAL_HISTORY_NICKNAME_KEY).value_or("history"_string);
        m_search_engine_settings.tabs_shortcut.enabled = search_engine->get_bool(SEARCH_LOCAL_TABS_ENABLED_KEY).value_or(true);
        m_search_engine_settings.tabs_shortcut.nickname = search_engine->get_string(SEARCH_LOCAL_TABS_NICKNAME_KEY).value_or("tabs"_string);

        if (auto enabled = search_engine->get(SEARCH_SUGGESTIONS_ENABLED_KEY); enabled.has_value()) {
            m_search_engine_settings.suggestions = enabled->is_bool() && enabled->as_bool();
        } else if (m_search_engine_settings.engine.has_value() && m_search_engine_settings.engine->suggestions.has_value()) {
            // NB: Only migrate suggestions when the old provider matches the selected search engine, so typed text
            //     does not start going to a different provider without the user's consent.
            if (auto legacy_engine = json.get_object("autocompleteEngine"sv); legacy_engine.has_value()) {
                auto legacy_name = legacy_engine->get_string("name"sv);
                m_search_engine_settings.suggestions = legacy_name.has_value()
                    && legacy_name->is_one_of("DuckDuckGo"sv, "Google"sv, "Kagi"sv, "Yahoo"sv)
                    && *legacy_name == m_search_engine_settings.engine->name;
            }
        }
        if (!search_engine->get(SEARCH_ADDRESS_SUGGESTIONS_KEY).has_value())
            m_search_engine_settings.address_suggestions_enabled = m_search_engine_settings.suggestions;
    }

    auto builtin_engines = effective_builtin_search_engines();
    for (auto& engine : m_custom_search_engines) {
        engine.nickname = engine.nickname.to_ascii_lowercase();
        if (engine.nickname.is_empty() || !is_valid_search_engine_nickname(engine.nickname)
            || search_engine_nickname_is_in_use(engine.nickname, builtin_engines, m_custom_search_engines, m_search_engine_settings, Optional<StringView> { StringView { engine.id } }))
            engine.nickname = unique_search_engine_nickname(engine.name, builtin_engines, m_custom_search_engines, m_search_engine_settings, Optional<StringView> { StringView { engine.id } });
    }
    if (m_search_engine_settings.engine.has_value()) {
        if (auto refreshed_engine = find_enabled_search_engine_by_id(m_search_engine_settings.engine->id); refreshed_engine.has_value())
            m_search_engine_settings.engine = refreshed_engine.release_value();
        else
            m_search_engine_settings.engine = first_enabled_builtin_search_engine();
    }

    auto load_site_setting = [&](AutoplaySiteSetting& site_setting, StringView key) {
        auto saved_settings = json.get_object(key);
        if (!saved_settings.has_value())
            return;

        if (auto policy = saved_settings->get_string(SITE_SETTING_POLICY_KEY); policy.has_value() && policy->is_ascii()) {
            auto policy_utf16 = Utf16View::from_ascii(*policy);
            if (auto parsed = Web::HTML::autoplay_policy_from_string(policy_utf16); parsed.has_value())
                site_setting.policy = *parsed;
        }

        if (auto site_filters = saved_settings->get_array(SITE_SETTING_SITE_FILTERS_KEY); site_filters.has_value()) {
            site_setting.site_filters.clear();

            site_filters->for_each([&](JsonValue const& site_filter) {
                if (!site_filter.is_object())
                    return;

                auto filter = site_filter.as_object().get_string(SITE_SETTING_FILTER_KEY);
                auto policy = site_filter.as_object().get_string(SITE_SETTING_POLICY_KEY);
                if (!filter.has_value() || filter->is_empty() || !policy.has_value() || !policy->is_ascii())
                    return;

                auto policy_utf16 = Utf16View::from_ascii(*policy);
                if (auto parsed = Web::HTML::autoplay_policy_from_string(policy_utf16); parsed.has_value())
                    site_setting.site_filters.set(*filter, *parsed);
            });
        }
    };

    load_site_setting(m_autoplay, AUTOPLAY_KEY);

    for (auto name : Web::Permissions::PERMISSION_NAMES) {
        if (auto setting = json.get_object(Web::Permissions::to_string(name)); setting.has_value()) {
            if (auto policy = setting->get_string(SITE_SETTING_POLICY_KEY); policy == "ask"sv)
                m_permission_policies.set(name, PermissionPolicy::Ask);
            else if (policy == "block"sv)
                m_permission_policies.set(name, PermissionPolicy::Block);
        }
    }

    if (auto global_privacy_control = json.get_bool(GLOBAL_PRIVACY_CONTROL_KEY); global_privacy_control.has_value())
        m_global_privacy_control = *global_privacy_control ? GlobalPrivacyControl::Yes : GlobalPrivacyControl::No;

    if (auto crash_report_sending = json.get_string(CRASH_REPORT_SENDING_KEY); crash_report_sending.has_value())
        m_crash_report_sending = crash_report_sending_from_string(*crash_report_sending);

    if (auto background_networking = json.get_object(BACKGROUND_NETWORKING_KEY); background_networking.has_value()) {
        if (auto enabled = background_networking->get_bool(BACKGROUND_NETWORKING_ENABLED_KEY); enabled.has_value())
            m_background_networking_enabled = *enabled;

        if (auto features = background_networking->get_object(BACKGROUND_NETWORKING_FEATURES_KEY); features.has_value()) {
            if (auto filter_list_updates_enabled = features->get_bool(CONTENT_BLOCKER_SUBSCRIPTION_UPDATES_KEY); filter_list_updates_enabled.has_value())
                m_filter_list_updates_enabled = *filter_list_updates_enabled;
#if defined(LADYBIRD_HAS_UPDATE_CHECK)
            if (auto update_checks_enabled = features->get_bool(UPDATE_CHECKS_KEY); update_checks_enabled.has_value())
                m_update_checks_enabled = *update_checks_enabled;
#endif
        }
    }

    if (auto content_blockers = json.get_object(CONTENT_BLOCKERS_KEY); content_blockers.has_value()) {
        if (auto content_blocker_enabled = content_blockers->get_bool(CONTENT_BLOCKER_ENABLED_KEY); content_blocker_enabled.has_value())
            m_content_blocker_enabled = *content_blocker_enabled;
        for (auto const& [key, field] : content_blocker_preference_fields) {
            if (auto value = content_blockers->get_bool(key); value.has_value())
                m_content_blocker_preferences.*field = *value;
        }

        if (auto tags = content_blockers->get_array(CONTENT_BLOCKER_SOCIAL_EMBED_TAGS_KEY); tags.has_value()) {
            u8 tag_mask = 0;
            bool valid = tags->values().size() <= 3;
            for (auto const& value : tags->values()) {
                if (!value.is_string()) {
                    valid = false;
                    break;
                }
                auto tag = parse_content_blocker_social_embed_tag(value.as_string());
                if (!tag.has_value() || (tag_mask & static_cast<u8>(*tag))) {
                    valid = false;
                    break;
                }
                tag_mask |= static_cast<u8>(*tag);
            }
            if (valid)
                m_content_blocker_social_embed_tag_mask = tag_mask;
            else
                warnln("Ignoring invalid saved content blocker social embed tag set");
        }

        if (auto sites = content_blockers->get_array(CONTENT_BLOCKER_DISABLED_SITES_KEY); sites.has_value()) {
            sites->for_each([&](JsonValue const& entry) {
                if (!entry.is_string())
                    return;
                if (auto host = Web::canonical_content_blocking_host(entry.as_string()); host.has_value())
                    m_content_blocker_disabled_sites.set(host.release_value());
            });
        }

        if (auto built_in_lists = content_blockers->get_object(CONTENT_BLOCKER_BUILT_IN_LISTS_KEY); built_in_lists.has_value()) {
            for (auto& list : m_content_blocker_lists)
                list.enabled = built_in_lists->get_bool(list.identifier).value_or(list.enabled);
        }

        for (auto key : { CONTENT_BLOCKER_CUSTOM_SUBSCRIPTIONS_KEY, CONTENT_BLOCKER_LOCAL_LISTS_KEY }) {
            auto lists = content_blockers->get_array(key);
            if (!lists.has_value())
                continue;
            for (auto const& value : lists->values()) {
                if (!value.is_object())
                    continue;
                auto identifier = value.as_object().get_string(CONTENT_BLOCKER_IDENTIFIER_KEY);
                auto enabled = value.as_object().get_bool(CONTENT_BLOCKER_ENABLED_KEY);
                auto source = value.as_object().get_string(key == CONTENT_BLOCKER_CUSTOM_SUBSCRIPTIONS_KEY ? CONTENT_BLOCKER_URL_KEY : CONTENT_BLOCKER_NAME_KEY);
                if (!identifier.has_value() || !is_valid_content_blocker_list_identifier(*identifier) || !enabled.has_value() || !source.has_value() || content_blocker_list(*identifier).has_value())
                    continue;
                Optional<URL::URL> url;
                if (key == CONTENT_BLOCKER_CUSTOM_SUBSCRIPTIONS_KEY) {
                    url = URL::Parser::basic_parse(*source);
                    if (!url.has_value() || !(url->scheme() == "http"sv || url->scheme() == "https"sv))
                        continue;
                }
                m_content_blocker_lists.append({ *identifier, *source, move(url), *enabled });
            }
        }

        if (auto filters = content_blockers->get_string(CONTENT_BLOCKER_CUSTOM_FILTERS_KEY); filters.has_value())
            m_custom_content_blocker_filters = *filters;

        if (auto rules = content_blockers->get_string(CONTENT_BLOCKER_DYNAMIC_RULES_KEY); rules.has_value() && rules->bytes().size() <= maximum_dynamic_content_blocker_rules_size) {
            Web::DynamicContentBlockingRules validator;
            auto imported = validator.replace_rules(*rules);
            if (!imported.is_error() && imported.value().diagnostics.is_empty())
                m_dynamic_content_blocking_rules = *rules;
            else
                warnln("Ignoring invalid saved dynamic content blocking rules");
        }
    }

    if (auto customization_sites = json.get_object(CUSTOMIZATION_SITES_KEY); customization_sites.has_value()) {
        m_customization_site_extension_fields = copy_unknown_settings_members(*customization_sites, is_known_customization_site_key);
        auto load_sites = [&](StringView key, HashTable<String>& target) {
            auto sites = customization_sites->get_array(key);
            if (!sites.has_value())
                return;
            for (auto const& value : sites->values()) {
                if (target.size() >= maximum_customization_site_gates)
                    break;
                if (!value.is_string() || value.as_string().bytes().size() > maximum_customization_site_host_bytes)
                    continue;
                auto canonical_host = Web::canonical_content_blocking_host(value.as_string());
                if (canonical_host.has_value())
                    target.set(canonical_host.release_value());
            }
        };
        load_sites(CUSTOMIZATION_DISABLED_SCRIPT_SITES_KEY, m_customization_site_settings.disabled_script_sites);
        load_sites(CUSTOMIZATION_DISABLED_STYLE_SITES_KEY, m_customization_site_settings.disabled_style_sites);
    }

    if (auto dns_settings = json.get(DNS_SETTINGS_KEY); dns_settings.has_value()) {
        m_dns_settings = parse_dns_settings(*dns_settings);
        if (dns_settings->is_object()) {
            m_dns_settings_are_automatic = !m_dns_settings.has<SystemDNS>() && dns_settings->as_object().get_bool("auto"sv).value_or(false);
            if (auto exceptions = dns_settings->as_object().get("exceptions"sv); exceptions.has_value())
                m_dns_exceptions = parse_dns_exceptions(*exceptions);
        }
    }

    if (auto config_variables = json.get_object(CONFIG_VARIABLES_KEY); config_variables.has_value()) {
        for (auto const& variable : config_variable_definitions()) {
            if (auto value = config_variables->get(variable.name); value.has_value()) {
                if (config_variable_value_is_valid(variable, *value))
                    m_config_variables[static_cast<size_t>(variable.id)] = *value;
            }
        }
    }
}

Settings Settings::create_from_json(JsonValue const& json)
{
    Settings settings { {} };
    settings.load_from_json(json);
    settings.start_transport();
    return settings;
}

Settings Settings::create_from_json(StringView json)
{
    auto value = JsonValue::from_string(json);
    if (value.is_error() || !value.value().is_object())
        return create_from_json(JsonValue { JsonObject {} });
    return create_from_json(value.release_value());
}

ByteString Settings::serialized() const
{
    return serialize_json().serialized().to_byte_string();
}

Settings::Transport::~Transport()
{
    FFI::webview_settings_destroy(settings);
}

ByteString Settings::last_open_directory(IsPrivate is_private) const
{
    auto const& directory = is_private == IsPrivate::Yes && !m_private_last_open_directory.is_empty()
        ? m_private_last_open_directory : m_last_open_directory;
    return directory.is_empty() || !FileSystem::is_directory(directory) ? Core::StandardPaths::home_directory() : directory;
}

void Settings::set_last_open_directory(StringView directory, IsPrivate is_private)
{
    auto& saved = is_private == IsPrivate::Yes ? m_private_last_open_directory : m_last_open_directory;
    if (saved == directory)
        return;
    saved = directory;
    if (is_private == IsPrivate::No)
        persist_settings();
}

void Settings::start_transport()
{
    auto json = serialized();
    m_transport = make<Transport>(FFI::webview_gribble_settings_create(ffi_bytes(json), ffi_bytes(m_settings_path)));
}

Optional<Settings::ChangesForHub> Settings::take_changes_for_hub()
{
    if (!m_transport)
        return {};
    ChangesForHub result;
    result.id = FFI::webview_settings_take_changes_for_hub(m_transport->settings, &result.json, set_byte_string);
    if (result.id == 0)
        return {};
    return result;
}

void Settings::apply_changes(StringView serialized_changes)
{
    auto changes = JsonValue::from_string(serialized_changes);
    if (changes.is_error() || !changes.value().is_object())
        return;
    auto candidate = serialize_json();
    apply_changes(candidate.as_object(), changes.value().as_object());
    replace_with_json(candidate, PersistChange::Yes);
}

void Settings::follow_hub(StringView json, u64 last_applied_change_id)
{
    VERIFY(m_transport);
    FFI::SettingsChange change {
        .tag = FFI::SettingsChange::Tag::SettingsOfHub,
        .settings_of_hub = { .json = ffi_bytes(json), .last_applied_change_id = last_applied_change_id },
    };
    FFI::webview_settings_change(m_transport->settings, &change);
    ByteString synchronized;
    FFI::webview_settings_serialize(m_transport->settings, &synchronized, set_byte_string);
    auto document = JsonValue::from_string(synchronized);
    if (!document.is_error())
        replace_with_json(document.value(), PersistChange::No);
}

void Settings::replace_with_json(JsonValue const& json, PersistChange persist_change)
{
    auto previous_config_variables = m_config_variables;
    auto previous_settings = serialize_json();

    // NB: Loading only sets what the JSON has, so what it leaves out must go back to its default first.
    reset_to_defaults();
    load_from_json(json);
    if (persist_change == PersistChange::Yes)
        persist_settings();

    // NB: Observers can do a lot of work, such as reloading the content blocker lists or reconfiguring DNS, so they only
    //     hear of what changed.
    auto current_settings = serialize_json();
    auto changed = [&](StringView key) {
        auto previous = previous_settings.as_object().get(key);
        auto current = current_settings.as_object().get(key);
        if (previous.has_value() != current.has_value())
            return true;
        return previous.has_value() && !previous->equals(*current);
    };
    auto new_tab_page_url_changed = changed(NEW_TAB_PAGE_URL_KEY);
    auto restore_previous_session_changed = changed(RESTORE_PREVIOUS_SESSION_KEY) || changed(STARTUP_SETTINGS_KEY);
    auto languages_changed = changed(LANGUAGES_KEY);
    auto appearance_changed = changed(APPEARANCE_KEY);
    auto content_settings_changed = changed(CONTENT_SETTINGS_KEY);
    auto tab_settings_changed = changed(TAB_SETTINGS_KEY);
    auto gesture_settings_changed = changed(GESTURE_SETTINGS_KEY);
    auto mouse_settings_changed = changed(MOUSE_SETTINGS_KEY);
    auto browsing_behavior_changed = changed(BROWSING_BEHAVIOR_KEY);
    auto search_engine_settings_changed = changed(SEARCH_ENGINE_KEY);
    auto autoplay_settings_changed = changed(AUTOPLAY_KEY);
    auto global_privacy_control_changed = changed(GLOBAL_PRIVACY_CONTROL_KEY);
    auto crash_report_sending_changed = changed(CRASH_REPORT_SENDING_KEY);
    auto dns_settings_changed = changed(DNS_SETTINGS_KEY);
    auto background_networking_settings_changed = changed(BACKGROUND_NETWORKING_KEY);
    auto content_blocker_settings_changed = changed(CONTENT_BLOCKERS_KEY);
    auto customization_site_settings_changed = changed(CUSTOMIZATION_SITES_KEY);

    Vector<Web::Permissions::PermissionName> changed_site_permissions;
    for (auto name : Web::Permissions::PERMISSION_NAMES) {
        if (changed(Web::Permissions::to_string(name)))
            changed_site_permissions.append(name);
    }

    for (auto& observer : m_observers) {
        if (new_tab_page_url_changed)
            observer.new_tab_page_url_changed();
        if (restore_previous_session_changed)
            observer.restore_previous_session_changed();
        if (languages_changed)
            observer.languages_changed();
        if (appearance_changed)
            observer.appearance_changed();
        if (content_settings_changed)
            observer.content_settings_changed();
        if (tab_settings_changed)
            observer.tab_settings_changed();
        if (gesture_settings_changed)
            observer.gesture_settings_changed();
        if (mouse_settings_changed)
            observer.mouse_settings_changed();
        if (browsing_behavior_changed)
            observer.browsing_behavior_changed();
        if (search_engine_settings_changed)
            observer.search_engine_settings_changed();
        if (autoplay_settings_changed)
            observer.autoplay_settings_changed();
        for (auto name : changed_site_permissions)
            observer.permission_settings_changed(name);
        if (global_privacy_control_changed)
            observer.global_privacy_control_changed();
        if (crash_report_sending_changed)
            observer.crash_report_sending_changed();
        if (dns_settings_changed)
            observer.dns_settings_changed();
        if (background_networking_settings_changed)
            observer.background_networking_settings_changed();
        if (content_blocker_settings_changed)
            observer.content_blocker_settings_changed();
        if (customization_site_settings_changed)
            observer.customization_site_settings_changed();
    }

    for (auto const& variable : config_variable_definitions()) {
        auto index = static_cast<size_t>(variable.id);
        if (m_config_variables[index].equals(previous_config_variables[index]))
            continue;
        for (auto& observer : m_observers)
            observer.config_variable_changed(variable.id);
    }
}

// NB: Changes go down into objects, so that two processes that change different members of one object, like the zoom
//     and the forced dark mode of different sites, do not undo each other.
JsonObject Settings::changes_between(JsonObject const& from, JsonObject const& to)
{
    JsonObject changes;
    to.for_each_member([&](auto const& key, auto const& value) {
        auto previous = from.get(key);
        if (previous.has_value() && previous->equals(value))
            return;
        if (previous.has_value() && previous->is_object() && value.is_object())
            changes.set(key, changes_between(previous->as_object(), value.as_object()));
        else
            changes.set(key, value);
    });
    from.for_each_member([&](auto const& key, auto const&) {
        if (!to.has(key))
            changes.set(key, JsonValue {});
    });
    return changes;
}

void Settings::apply_changes(JsonObject& settings, JsonObject const& changes)
{
    changes.for_each_member([&](auto const& key, auto const& value) {
        if (value.is_null()) {
            settings.remove(key);
            return;
        }
        if (value.is_object()) {
            // NB: A change to an object that is not here yet still carries no removed members into it.
            if (!settings.get_object(key).has_value())
                settings.set(key, JsonObject {});
            apply_changes(*settings.get_object(key), value.as_object());
            return;
        }
        settings.set(key, value);
    });
}

Settings Settings::create(ByteString settings_path, Vector<String> platform_languages)
{
    Settings settings { move(settings_path) };

    // The user's first platform language, then that language alone (en-US, then en): the list a browser starts with.
    platform_languages.remove_all_matching([](auto const& language) { return !Unicode::is_locale_available(language); });
    if (!platform_languages.is_empty()) {
        Vector<String> languages { platform_languages.first() };
        if (auto separator = languages.first().find_byte_offset('-'); separator.has_value()) {
            auto language = MUST(languages.first().substring_from_byte_offset(0, *separator));
            if (Unicode::is_locale_available(language))
                languages.append(move(language));
        }
        settings.m_languages = move(languages);
    }

    auto settings_json = read_json_file(settings.m_settings_path);
    if (settings_json.is_error()) {
        warnln("Unable to read Ladybird settings: {}", settings_json.error());
        settings.start_transport();
        return settings;
    }

    settings.load_from_json(settings_json.value());

    bool search_settings_need_migration = false;
    if (auto search = settings_json.value().get_object(SEARCH_ENGINE_KEY); search.has_value()) {
        search_settings_need_migration = !search->get("defaultEngineId"sv).has_value()
            || !search->get(SEARCH_ADDRESS_SUGGESTIONS_KEY).has_value()
            || !search->get("privateEngineId"sv).has_value()
            || !search->get("imageEngineId"sv).has_value();
        if (auto custom = search->get_array(SEARCH_ENGINE_CUSTOM_KEY); custom.has_value()) {
            custom->for_each([&](JsonValue const& engine) {
                if (!engine.is_object()
                    || !engine.as_object().get_string(SEARCH_ENGINE_ID_KEY).has_value()
                    || !engine.as_object().get_string(SEARCH_ENGINE_NICKNAME_KEY).has_value())
                    search_settings_need_migration = true;
            });
        }
    } else if (settings_json.value().get_object("autocompleteEngine"sv).has_value()) {
        search_settings_need_migration = true;
    }
    settings.start_transport();
    if (search_settings_need_migration)
        settings.persist_settings();

    return settings;
}

Settings::Settings(ByteString settings_path)
    : m_settings_path(move(settings_path))
{
    reset_to_defaults();
}

void Settings::reset_to_defaults()
{
    static_cast<SettingsData&>(*this) = SettingsData();
    m_content_settings.force_dark_options = default_force_dark_options();
    m_new_tab_page_url = default_new_tab_page_url();
    m_startup_settings = {};
    m_startup_settings.homepage_url = m_new_tab_page_url;
    m_startup_settings.start_page_url = m_new_tab_page_url;
    m_languages = Web::default_preferred_languages();
    m_filter_list_updates_enabled = true;
    m_content_blocker_enabled = true;
    m_content_blocker_preferences = {};

    for (auto const& variable : config_variable_definitions()) {
        m_config_variables[static_cast<size_t>(variable.id)] = variable.default_value;
    }

    enum class ListCategory {
        General,
        Language,
    };
    auto add_list = [&](StringView identifier, StringView name, StringView description, StringView url, ListCategory category = ListCategory::General) {
        m_content_blocker_lists.append({ MUST(String::from_utf8(identifier)), MUST(String::from_utf8(name)),
            URL::Parser::basic_parse(url), false, true, category == ListCategory::Language, MUST(String::from_utf8(description)) });
    };
    add_list("easyList"sv, "EasyList"sv, "Blocks advertising on English-language websites."sv, "https://easylist.to/easylist/easylist.txt"sv);
    add_list("easyPrivacy"sv, "EasyPrivacy"sv, "Blocks tracking scripts, pixels, and other tracking requests."sv, "https://easylist.to/easylist/easyprivacy.txt"sv);
    add_list("easyListCookie"sv, "EasyList Cookie List"sv, "Blocks cookie banners and other cookie notices."sv, "https://secure.fanboy.co.nz/fanboy-cookiemonster.txt"sv);
    add_list("fanboyAnnoyances"sv, "Fanboy's Annoyance List"sv, "Blocks pop-ups, social widgets, newsletters, and other annoyances."sv, "https://secure.fanboy.co.nz/fanboy-annoyance.txt"sv);
    add_list("fanboySocial"sv, "Fanboy's Social Blocking List"sv, "Blocks social media widgets and other social content."sv, "https://easylist.to/easylist/fanboy-social.txt"sv);
    add_list("adblockWarningRemoval"sv, "Adblock Warning Removal List"sv, "Blocks warnings aimed at people who use a content blocker."sv, "https://easylist-downloads.adblockplus.org/antiadblockfilters.txt"sv);
    add_list("abpindo"sv, "ABPindo"sv, "Blocks advertising on Indonesian and Malaysian websites."sv, "https://raw.githubusercontent.com/heradhis/indonesianadblockrules/master/subscriptions/abpindo.txt"sv, ListCategory::Language);
    add_list("abpvn"sv, "ABPVN List"sv, "Blocks advertising on Vietnamese websites."sv, "https://abpvn.com/filter/abpvn-IPl6HE.txt"sv, ListCategory::Language);
    add_list("bulgarianList"sv, "Bulgarian list"sv, "Blocks advertising on Bulgarian websites."sv, "https://stanev.org/abp/adblock_bg.txt"sv, ListCategory::Language);
    add_list("nordicFilters"sv, "Dandelion Sprout's Nordic Filters"sv, "Blocks advertising on Nordic-language websites."sv, "https://raw.githubusercontent.com/DandelionSprout/adfilt/master/NorwegianExperimentalList%20alternate%20versions/NordicFiltersABP-Inclusion.txt"sv, ListCategory::Language);
    add_list("easyListChina"sv, "EasyList China"sv, "Blocks advertising on Chinese websites."sv, "https://easylist-downloads.adblockplus.org/easylistchina.txt"sv, ListCategory::Language);
    add_list("easyListCzechAndSlovak"sv, "EasyList Czech and Slovak"sv, "Blocks advertising on Czech and Slovak websites."sv, "https://raw.githubusercontent.com/tomasko126/easylistczechandslovak/master/filters.txt"sv, ListCategory::Language);
    add_list("easyListDutch"sv, "EasyList Dutch"sv, "Blocks advertising on Dutch websites."sv, "https://easylist-downloads.adblockplus.org/easylistdutch.txt"sv, ListCategory::Language);
    add_list("easyListGermany"sv, "EasyList Germany"sv, "Blocks advertising on German websites."sv, "https://easylist.to/easylistgermany/easylistgermany.txt"sv, ListCategory::Language);
    add_list("easyListHebrew"sv, "EasyList Hebrew"sv, "Blocks advertising on Hebrew-language websites."sv, "https://raw.githubusercontent.com/easylist/EasyListHebrew/master/EasyListHebrew.txt"sv, ListCategory::Language);
    add_list("easyListItaly"sv, "EasyList Italy"sv, "Blocks advertising on Italian websites."sv, "https://easylist-downloads.adblockplus.org/easylistitaly.txt"sv, ListCategory::Language);
    add_list("easyListLithuania"sv, "EasyList Lithuania"sv, "Blocks advertising on Lithuanian websites."sv, "https://raw.githubusercontent.com/EasyList-Lithuania/easylist_lithuania/master/easylistlithuania.txt"sv, ListCategory::Language);
    add_list("easyListPolish"sv, "EasyList Polish"sv, "Blocks advertising on Polish websites."sv, "https://easylist-downloads.adblockplus.org/easylistpolish.txt"sv, ListCategory::Language);
    add_list("easyListPortuguese"sv, "EasyList Portuguese"sv, "Blocks advertising on Portuguese-language websites."sv, "https://easylist-downloads.adblockplus.org/easylistportuguese.txt"sv, ListCategory::Language);
    add_list("easyListSpanish"sv, "EasyList Spanish"sv, "Blocks advertising on Spanish-language websites."sv, "https://easylist-downloads.adblockplus.org/easylistspanish.txt"sv, ListCategory::Language);
    add_list("indianList"sv, "IndianList"sv, "Blocks advertising on websites in languages of India and Sri Lanka."sv, "https://easylist-downloads.adblockplus.org/indianlist.txt"sv, ListCategory::Language);
    add_list("koreanList"sv, "KoreanList"sv, "Blocks advertising on Korean websites."sv, "https://easylist-downloads.adblockplus.org/koreanlist.txt"sv, ListCategory::Language);
    add_list("latvianList"sv, "Latvian List"sv, "Blocks advertising on Latvian websites."sv, "https://raw.githubusercontent.com/Latvian-List/adblock-latvian/master/lists/latvian-list.txt"sv, ListCategory::Language);
    add_list("listeAR"sv, "Liste AR"sv, "Blocks advertising on Arabic websites."sv, "https://easylist-downloads.adblockplus.org/liste_ar.txt"sv, ListCategory::Language);
    add_list("listeFR"sv, "Liste FR"sv, "Blocks advertising on French websites."sv, "https://easylist-downloads.adblockplus.org/liste_fr.txt"sv, ListCategory::Language);
    add_list("roList"sv, "ROList"sv, "Blocks advertising on Romanian websites."sv, "https://zoso.ro/pages/rolist.txt"sv, ListCategory::Language);
    add_list("ruAdList"sv, "RU AdList"sv, "Blocks advertising on Russian and Ukrainian websites."sv, "https://easylist-downloads.adblockplus.org/ruadlist.txt"sv, ListCategory::Language);
    // TurtleCute is not in any upstream catalog, so it cannot be enabled by the merge below;
    // it ships enabled here like the other sources' own defaults.
    add_list("turtleCuteHostList"sv, "TurtleCute Host List"sv, "Blocks common advertising and tracking hosts and includes TurtleCute benchmark rules."sv, "https://adblock.turtlecute.org/d3host.adblock"sv);
    m_content_blocker_lists.last().catalog_sources.append("TurtleCute"_string);
    m_content_blocker_lists.last().enabled = true;

    auto brave_catalog = Core::Resource::load_from_uri("resource://ladybird/content-blocking/brave-catalog.json"sv);
    auto ublock_catalog = Core::Resource::load_from_uri("resource://ladybird/content-blocking/ublock-assets.json"sv);
    if (!brave_catalog.is_error() && !ublock_catalog.is_error() && brave_catalog.value()->is_file() && ublock_catalog.value()->is_file()) {
        auto catalog = ContentBlockingCatalog::from_upstream_json(brave_catalog.value()->data(), ublock_catalog.value()->data());
        if (!catalog.is_error())
            merge_content_blocking_catalog(catalog.value());
        else
            warnln("Unable to read the packaged content blocking catalogs: {}", catalog.error());
    }
}

void Settings::merge_content_blocking_catalog(ContentBlockingCatalog const& catalog)
{
    // Catalog provenance is accumulated entry-by-entry (for example, Brave may list
    // EasyPrivacy before uBlock Origin contributes its default-selection metadata).
    // Snapshot eligibility before merging so the first matching default source can
    // enable a legacy built-in exactly once without being hidden by earlier provenance.
    // Settings::create applies saved enabled choices after the constructor's initial merge.
    HashTable<String> initially_unassociated_built_in_ids;
    for (auto const& list : m_content_blocker_lists) {
        if (list.built_in && list.catalog_sources.is_empty())
            initially_unassociated_built_in_ids.set(list.identifier);
    }

    auto is_default_subscription = [](ContentBlockingCatalogEntry const& entry) {
        // Every referenced ecosystem marks the lists it ships enabled by default, so honour
        // that flag across uBlock Origin, Brave and the rest rather than a hand-picked subset.
        if (entry.recommended_by_upstream)
            return true;
        // Backstop: the known uBlock defaults stay on even if a catalog omits the flag.
        for (auto const& source : entry.provenance) {
            if (source.ecosystem != ContentBlockingEcosystem::UBlockOrigin)
                continue;
            if (source.source_id.is_one_of(
                    "easylist"sv,
                    "easyprivacy"sv,
                    "ublock-filters"sv,
                    "ublock-badware"sv,
                    "ublock-privacy"sv,
                    "ublock-unbreak"sv,
                    "ublock-quick-fixes"sv))
                return true;
        }
        return false;
    };

    // The same subscription is published from more than one URL (easylist.to's EasyPrivacy and
    // uBlock Origin's mirror of it, for example). Those land in separate rows because they share
    // no URL, so turn on only the first rather than enabling the same list twice.
    auto name_already_enabled = [&](String const& name) {
        return any_of(m_content_blocker_lists, [&](auto const& list) {
            return list.built_in && list.enabled && list.name == name;
        });
    };

    for (auto const& entry : catalog.entries()) {
        auto matches_url = [&](URL::URL const& url) {
            if (url == entry.url)
                return true;
            return any_of(entry.mirrors, [&](auto const& mirror) { return url == mirror; });
        };
        auto existing = m_content_blocker_lists.find_if([&](auto const& list) {
            return (list.url.has_value() && matches_url(*list.url))
                || any_of(list.mirrors, matches_url);
        });
        if (existing == m_content_blocker_lists.end()) {
            // Catalog URLs are not safe filenames. Keep identifiers opaque and compatible with saved settings.
            auto digest = encode_hex(Crypto::Hash::digest(Crypto::Hash::HashKind::SHA256, entry.stable_id.bytes()).bytes());
            auto identifier = MUST(String::formatted("catalog-{}", digest));
            m_content_blocker_lists.append({ move(identifier), entry.title, entry.url,
                is_default_subscription(entry) && !name_already_enabled(entry.title), true,
                entry.category == ContentBlockingCategory::Language });
            existing = m_content_blocker_lists.end() - 1;
        } else if (initially_unassociated_built_in_ids.contains(existing->identifier)) {
            if (existing->catalog_sources.is_empty())
                existing->catalog_sources.append("Ladybird"_string);
            // The local snapshot distinguishes this first metadata merge from a later
            // catalog refresh, preserving saved explicit opt-outs after Settings::create.
            if (is_default_subscription(entry) && !name_already_enabled(existing->name))
                existing->enabled = true;
        }
        // Do not replace the original URL/identifier or the user's enabled choice when adding provenance.
        existing->recommended_by_upstream |= entry.recommended_by_upstream;
        auto add_mirror = [&](URL::URL const& url) {
            if ((!existing->url.has_value() || url != *existing->url) && !existing->mirrors.contains_slow(url))
                existing->mirrors.append(url);
        };
        add_mirror(entry.url);
        for (auto const& mirror : entry.mirrors)
            add_mirror(mirror);
        for (auto const& source : entry.provenance) {
            auto label = source.ecosystem == ContentBlockingEcosystem::Brave ? "Brave"sv
                : source.ecosystem == ContentBlockingEcosystem::UBlockOrigin ? "uBlock Origin"sv
                                                                             : "Custom"sv;
            auto name = MUST(String::from_utf8(label));
            if (!existing->catalog_sources.contains_slow(name))
                existing->catalog_sources.append(move(name));
        }
    }
}

JsonValue Settings::serialize_json() const
{
    JsonObject settings;
    if (!m_last_open_directory.is_empty())
        settings.set("lastOpenDirectory"sv, m_last_open_directory.view());
    settings.set(SETTINGS_SCHEMA_VERSION_KEY, 2);
    settings.set(FIRST_RUN_COMPLETE_KEY, m_first_run_complete);
    settings.set(NEW_TAB_PAGE_URL_KEY, m_new_tab_page_url.serialize());
    settings.set(RESTORE_PREVIOUS_SESSION_KEY, m_restore_previous_session);
    JsonObject startup = m_startup_extension_fields;
    startup.set(STARTUP_MODE_KEY, startup_mode_to_string(m_startup_settings.mode));
    startup.set(HOMEPAGE_URL_KEY, m_startup_settings.homepage_url.serialize());
    startup.set(START_PAGE_URL_KEY, m_startup_settings.start_page_url.serialize());
    JsonArray startup_urls;
    startup_urls.ensure_capacity(m_startup_settings.startup_urls.size());
    for (auto const& url : m_startup_settings.startup_urls)
        startup_urls.must_append(url.serialize());
    startup.set(STARTUP_URLS_KEY, move(startup_urls));
    startup.set(LAZY_RESTORE_TABS_KEY, m_startup_settings.lazy_restore_tabs);
    startup.set(NEW_TAB_PAGE_MODE_KEY, new_tab_page_mode_to_string(m_startup_settings.new_tab_page_mode));
    startup.set(SPECIFIC_NEW_TAB_PAGE_URL_KEY, m_startup_settings.specific_new_tab_page_url.serialize());
    settings.set(STARTUP_SETTINGS_KEY, move(startup));

    JsonObject window_settings;
    if (m_window_settings.position.has_value()) {
        JsonObject position;
        position.set(WINDOW_X_KEY, m_window_settings.position->x());
        position.set(WINDOW_Y_KEY, m_window_settings.position->y());
        window_settings.set(WINDOW_POSITION_KEY, move(position));
    }

    JsonObject window_size;
    window_size.set(WINDOW_WIDTH_KEY, m_window_settings.size.width());
    window_size.set(WINDOW_HEIGHT_KEY, m_window_settings.size.height());
    window_settings.set(WINDOW_SIZE_KEY, move(window_size));
    window_settings.set(WINDOW_MAXIMIZED_KEY, m_window_settings.maximized);
    settings.set(WINDOW_SETTINGS_KEY, move(window_settings));

    JsonArray languages;
    languages.ensure_capacity(m_languages.size());
    for (auto const& language : m_languages)
        languages.must_append(language);
    settings.set(LANGUAGES_KEY, move(languages));
    settings.set(TRANSLATION_PREFERS_HIGHER_QUALITY_KEY, m_translation_prefers_higher_quality);

    JsonObject appearance = m_appearance_extension_fields;
    appearance.set(SHOW_ALL_TABS_BUTTON_KEY, m_appearance.show_all_tabs_button);
    appearance.set(SHOW_SIDEBAR_BUTTON_KEY, m_appearance.show_sidebar_button);
    appearance.set(SHOW_HOME_BUTTON_KEY, m_appearance.show_home_button);
    appearance.set(SHOW_MENU_BAR_KEY, m_appearance.show_menu_bar);
    appearance.set(ALWAYS_SHOW_SCROLLBARS_KEY, m_appearance.always_show_scrollbars);
    appearance.set("vsync"sv, m_appearance.vsync);
    appearance.set("fpsCap"sv, m_appearance.fps_cap);
    appearance.set("videoFrameGeneration"sv, m_appearance.video_frame_generation);
    appearance.set(VIDEO_UPSCALING_KEY, to_underlying(m_appearance.video_upscaling));
    appearance.set(CANVAS_UPSCALING_KEY, to_underlying(m_appearance.canvas_upscaling));
    appearance.set(SHOW_BOOKMARKS_BAR_KEY, show_bookmarks_bar_to_string(m_appearance.show_bookmarks_bar));
    appearance.set(BOOKMARKS_BAR_ONLY_ON_NEW_TAB_KEY, m_appearance.bookmarks_bar_only_on_new_tab);
    appearance.set(INTERFACE_THEME_KEY, theme_preference_to_string(m_appearance.interface_theme));
    appearance.set(WEBSITE_COLOR_SCHEME_KEY, theme_preference_to_string(m_appearance.website_color_scheme));
    appearance.set(COLOR_THEME_KEY, color_theme_to_string(m_appearance.color_theme));
    appearance.set(REDUCED_EMOJIS_KEY, m_appearance.reduced_emojis);
    appearance.set(UI_DENSITY_KEY, m_appearance.density == BrowserUIDensity::Compact ? "compact"sv : "regular"sv);
    appearance.set(COMPACT_TAB_TITLES_KEY, m_appearance.compact_tab_titles);
    if (m_appearance.browser_font_family.has_value())
        appearance.set(BROWSER_FONT_FAMILY_KEY, *m_appearance.browser_font_family);
    if (m_appearance.browser_font_size.has_value() && *m_appearance.browser_font_size >= 10 && *m_appearance.browser_font_size <= 24)
        appearance.set(BROWSER_FONT_SIZE_KEY, *m_appearance.browser_font_size);
    appearance.set(CHROME_ROUNDNESS_KEY, m_appearance.chrome_roundness);
    appearance.set(SPECIFY_EDGE_HARDNESS_KEY, m_appearance.specify_edge_hardness);
    if (m_appearance.mac_window_control_style.has_value())
        appearance.set(MAC_WINDOW_CONTROL_STYLE_KEY, *m_appearance.mac_window_control_style);
    if (m_appearance.mac_window_controls_on_left.has_value())
        appearance.set(MAC_WINDOW_CONTROLS_ON_LEFT_KEY, *m_appearance.mac_window_controls_on_left);
    appearance.set(LOW_MOTION_KEY, m_appearance.low_motion);
    appearance.set(BRAND_BAND_BELOW_TABS_KEY, m_appearance.brand_band_below_tabs);
    appearance.set(SHOW_STATUS_BAR_KEY, m_appearance.show_status_bar);
    if (m_appearance.new_tab_background.has_value()) {
        auto const& background = *m_appearance.new_tab_background;
        JsonObject serialized_background;
        serialized_background.set("baseColor"sv, background.base_color);
        serialized_background.set("enabled"sv, background.enabled);
        serialized_background.set("pattern"sv, background.pattern);
        serialized_background.set("color"sv, background.color);
        serialized_background.set("intensity"sv, background.intensity);
        serialized_background.set("size"sv, background.size);
        auto controls = normalize_background_controls(background.controls);
        if (!controls.is_empty())
            serialized_background.set("controls"sv, JsonValue { move(controls) });
        appearance.set(NEW_TAB_BACKGROUND_KEY, move(serialized_background));
    }
    settings.set(APPEARANCE_KEY, move(appearance));

    JsonObject zoom_per_host;
    for (auto const& [host, zoom_level] : m_content_settings.zoom_per_host)
        zoom_per_host.set(host, zoom_level);

    JsonObject content_settings;
    content_settings.set(DEFAULT_ZOOM_LEVEL_FACTOR_KEY, m_content_settings.default_zoom_level_factor);
    content_settings.set(ZOOM_PER_HOST_KEY, move(zoom_per_host));
    content_settings.set(ENABLE_FORCE_DARK_KEY, m_content_settings.enable_force_dark);
    content_settings.set(FORCE_DARK_OPTIONS_KEY, m_content_settings.force_dark_options);
    JsonObject force_dark_per_host;
    for (auto const& [host, enabled] : m_content_settings.force_dark_per_host)
        force_dark_per_host.set(host, enabled);
    content_settings.set(FORCE_DARK_PER_HOST_KEY, move(force_dark_per_host));
    JsonObject background_only;
    for (auto const& host : m_content_settings.background_only_per_host)
        background_only.set(host, true);
    content_settings.set(BACKGROUND_ONLY_PER_HOST_KEY, move(background_only));
    auto serialize_selector_map = [](auto const& map) {
        JsonObject out;
        for (auto const& [host, selectors] : map) {
            JsonArray arr;
            for (auto const& sel : selectors)
                arr.must_append(sel);
            out.set(host, move(arr));
        }
        return out;
    };
    content_settings.set(ELEMENT_BACKGROUND_SELECTORS_KEY, serialize_selector_map(m_content_settings.element_background_selectors_per_host));
    content_settings.set(ELEMENT_INVERT_SELECTORS_KEY, serialize_selector_map(m_content_settings.element_invert_selectors_per_host));
    settings.set(CONTENT_SETTINGS_KEY, move(content_settings));

    JsonObject tab_settings = m_tab_settings_extension_fields;
    tab_settings.set(TAB_BAR_POSITION_KEY, tab_bar_position_to_string(m_tab_settings.tab_bar_position));
    tab_settings.set(TABS_ON_TOP_KEY, m_tab_settings.tabs_on_top);
    tab_settings.set(SHOW_TAB_CLOSE_BUTTON_KEY, m_tab_settings.show_tab_close_button);
    tab_settings.set(RESERVE_TAB_CLOSE_SPACE_KEY, m_tab_settings.reserve_tab_close_space);
    tab_settings.set(TAB_CLOSE_BUTTON_POLICY_KEY, tab_close_button_policy_to_string(m_tab_settings.tab_close_button_policy));
    tab_settings.set(TAB_CLOSE_BUTTON_SIDE_KEY, tab_close_button_side_to_string(m_tab_settings.tab_close_button_side));
    tab_settings.set(TAB_OVERFLOW_MODE_KEY, tab_overflow_mode_to_string(m_tab_settings.tab_overflow_mode));
    tab_settings.set(ACTIVE_TAB_MINIMUM_WIDTH_KEY, m_tab_settings.active_tab_minimum_width);
    tab_settings.set(LIMIT_TAB_WIDTH_KEY, m_tab_settings.limit_tab_width);
    tab_settings.set(MAXIMUM_TAB_WIDTH_KEY, m_tab_settings.maximum_tab_width);
    tab_settings.set(HIDE_PINNED_TAB_TITLES_KEY, m_tab_settings.hide_pinned_tab_titles);
    tab_settings.set(HORIZONTAL_TAB_ALIGNMENT_KEY, horizontal_tab_alignment_to_string(m_tab_settings.horizontal_tab_alignment));
    tab_settings.set(COMPACT_TAB_STYLE_KEY, m_tab_settings.compact_tab_style);
    tab_settings.set(STACKING_ENABLED_KEY, m_tab_settings.stacking_enabled);
    tab_settings.set(STACKING_DROP_DELAY_MS_KEY, m_tab_settings.stacking_drop_delay_ms);
    tab_settings.set(OPEN_NEW_TABS_IN_CURRENT_STACK_KEY, m_tab_settings.open_new_tabs_in_current_stack);
    tab_settings.set(ACTIVATE_RELATED_TAB_ON_CLOSE_KEY, m_tab_settings.activate_related_tab_on_close);
    tab_settings.set(CLOSE_TAB_ACTIVATION_POLICY_KEY, close_tab_activation_policy_to_string(m_tab_settings.close_tab_activation_policy));
    tab_settings.set(FOCUS_PAGE_ON_NEW_TAB_KEY, m_tab_settings.focus_page_on_new_tab);
    tab_settings.set(NEW_TAB_POSITION_KEY, new_tab_position_to_string(m_tab_settings.new_tab_position));
    tab_settings.set(DUPLICATE_TAB_POSITION_KEY, duplicate_tab_position_to_string(m_tab_settings.duplicate_tab_position));
    tab_settings.set(TAB_LOAD_POLICY_KEY, tab_load_policy_to_string(m_tab_settings.tab_load_policy));
    tab_settings.set(TAB_LOAD_THRESHOLD_KEY, m_tab_settings.tab_load_threshold);
    tab_settings.set(OPEN_LINKS_IN_BACKGROUND_KEY, m_tab_settings.open_links_in_background);
    tab_settings.set(KEEP_WINDOW_OPEN_ON_LAST_TAB_KEY, m_tab_settings.keep_window_open_on_last_tab);
    tab_settings.set(CONFIRM_CLOSE_TABS_KEY, m_tab_settings.confirm_close_tabs);
    tab_settings.set(CONFIRM_CLOSE_TAB_THRESHOLD_KEY, m_tab_settings.confirm_close_tab_threshold);
    tab_settings.set(LEAF_DOUBLE_CLICK_ACTION_KEY, leaf_double_click_action_to_string(m_tab_settings.leaf_double_click_action));
    tab_settings.set(REMOVE_TAB_SPACING_MAXIMIZED_KEY, m_tab_settings.remove_tab_spacing_maximized);
    tab_settings.set(ALIGN_NEXT_CLOSE_BUTTON_KEY, m_tab_settings.align_next_close_button);
    tab_settings.set(AUTO_OPEN_STACK_EDITOR_KEY, m_tab_settings.auto_open_stack_editor);
    tab_settings.set(SHOW_TAB_PREVIEW_POPUP_KEY, m_tab_settings.show_tab_preview_popup);
    tab_settings.set(SHOW_TAB_THUMBNAILS_KEY, m_tab_settings.show_tab_thumbnails);
    tab_settings.set(TAB_THUMBNAIL_HEIGHT_KEY, m_tab_settings.tab_thumbnail_height);
    tab_settings.set(SHOW_TAB_MEMORY_USAGE_KEY, m_tab_settings.show_tab_memory_usage);
    tab_settings.set(DIM_HIBERNATED_TABS_KEY, m_tab_settings.dim_hibernated_tabs);
    tab_settings.set(DETECT_PAGE_TITLE_NOTIFICATIONS_KEY, m_tab_settings.detect_page_title_notifications);
    tab_settings.set(SHOW_UNREAD_INDICATORS_KEY, m_tab_settings.show_unread_indicators);
    tab_settings.set(UNREAD_INDICATOR_STYLE_KEY, tab_unread_indicator_style_to_string(m_tab_settings.unread_indicator_style));
    tab_settings.set(INACTIVE_TAB_DAYS_KEY, m_tab_settings.inactive_tab_days);
    tab_settings.set(LOAD_PROGRESS_MODE_KEY, tab_load_progress_mode_to_string(m_tab_settings.load_progress_mode));
    tab_settings.set(CYCLE_ORDER_KEY, tab_cycle_order_to_string(m_tab_settings.cycle_order));
    tab_settings.set(SHOW_TAB_CYCLER_KEY, m_tab_settings.show_tab_cycler);
    tab_settings.set(CYCLER_PRESENTATION_KEY, tab_cycler_presentation_to_string(m_tab_settings.cycler_presentation));
    tab_settings.set(SWITCH_TABS_BY_SCROLLING_KEY, m_tab_settings.switch_tabs_by_scrolling);
    tab_settings.set(MINIMIZE_ACTIVE_TAB_KEY, m_tab_settings.minimize_active_tab);
    tab_settings.set(TAB_SELECTION_ENABLED_KEY, m_tab_settings.tab_selection_enabled);
    tab_settings.set(INCLUDE_ACTIVE_TAB_IN_INITIAL_SELECTION_KEY, m_tab_settings.include_active_tab_in_initial_selection);
    tab_settings.set(AUDIO_POLICY_KEY, tab_audio_policy_to_string(m_tab_settings.audio_policy));
    tab_settings.set(TILING_ENABLED_KEY, m_tab_settings.tiling_enabled);
    tab_settings.set(SHOW_TITLE_BAR_ON_EACH_TILE_KEY, m_tab_settings.show_title_bar_on_each_tile);
    tab_settings.set(HORIZONTAL_TAB_MIN_WIDTH_PRESET_KEY, horizontal_tab_min_width_preset_to_string(m_tab_settings.horizontal_tab_min_width_preset));
    tab_settings.set(VERTICAL_TABS_ENABLED_KEY, m_tab_settings.vertical_tabs_enabled);
    tab_settings.set(VERTICAL_TABS_EXPANDED_KEY, m_tab_settings.vertical_tabs_expanded);
    tab_settings.set(OPEN_SETTINGS_IN_NEW_WINDOW_KEY, m_tab_settings.open_settings_in_new_window);
    tab_settings.set(VERTICAL_TABS_EXPAND_ON_HOVER_KEY, m_tab_settings.vertical_tabs_expand_on_hover);
    tab_settings.set(VERTICAL_TABS_POSITION_KEY, vertical_tabs_position_to_string(m_tab_settings.vertical_tabs_position));
    if (m_tab_settings.vertical_tabs_expanded_width.has_value())
        tab_settings.set(VERTICAL_TABS_EXPANDED_WIDTH_KEY, *m_tab_settings.vertical_tabs_expanded_width);
    switch (m_tab_settings.stack_presentation) {
    case TabStackPresentation::TwoLevel:
        tab_settings.set(TAB_STACK_PRESENTATION_KEY, "two-level"sv);
        break;
    case TabStackPresentation::Accordion:
        tab_settings.set(TAB_STACK_PRESENTATION_KEY, "accordion"sv);
        break;
    case TabStackPresentation::Compact:
        tab_settings.set(TAB_STACK_PRESENTATION_KEY, "compact"sv);
        break;
    }
    tab_settings.set(AUTOMATIC_HIBERNATION_ENABLED_KEY, m_tab_settings.automatic_hibernation_enabled);
    tab_settings.set(AUTOMATIC_HIBERNATION_TIMEOUT_MINUTES_KEY, m_tab_settings.automatic_hibernation_timeout_minutes);
    JsonArray hibernation_site_exclusions;
    hibernation_site_exclusions.ensure_capacity(m_tab_settings.hibernation_site_exclusions.size());
    for (auto const& site : m_tab_settings.hibernation_site_exclusions)
        hibernation_site_exclusions.must_append(site);
    tab_settings.set(HIBERNATION_SITE_EXCLUSIONS_KEY, move(hibernation_site_exclusions));
    if (m_tab_settings.extension_side_panel_width.has_value())
        tab_settings.set(EXTENSION_SIDE_PANEL_WIDTH_KEY, *m_tab_settings.extension_side_panel_width);
    tab_settings.set(EVERYTHING_IN_SIDEBAR_KEY, m_tab_settings.everything_in_sidebar);
    tab_settings.set(INLINE_ADDRESS_EDITING_KEY, m_tab_settings.inline_address_editing);
    tab_settings.set(DISCARD_HIDDEN_TABS_AFTER_MINUTES_KEY, m_tab_settings.discard_hidden_tabs_after_minutes);
    tab_settings.set(TAB_PROCESSES_KEY, tab_processes_to_string(m_tab_settings.tab_processes));
    tab_settings.set(KEEP_SPARE_WEB_CONTENT_PROCESS_KEY, m_tab_settings.keep_spare_web_content_process);
    settings.set(TAB_SETTINGS_KEY, move(tab_settings));

    auto gesture_settings = MUST(Web::Interaction::encode_gesture_configuration(m_gesture_settings));
    settings.set(GESTURE_SETTINGS_KEY, MUST(JsonValue::from_string(gesture_settings)));
    auto mouse_settings = MUST(Web::Interaction::encode_mouse_configuration(m_mouse_settings));
    settings.set(MOUSE_SETTINGS_KEY, MUST(JsonValue::from_string(mouse_settings)));

    JsonObject browsing_behavior;
    browsing_behavior.set(ENABLE_AUTOSCROLL_KEY, m_browsing_behavior.enable_autoscroll);
    browsing_behavior.set(ENABLE_PRIMARY_PASTE_KEY, m_browsing_behavior.enable_primary_paste);
    settings.set(BROWSING_BEHAVIOR_KEY, move(browsing_behavior));

    JsonArray custom_search_engines;
    custom_search_engines.ensure_capacity(m_custom_search_engines.size());
    for (auto const& engine : m_custom_search_engines)
        custom_search_engines.must_append(serialize_search_engine_record(engine, true));

    JsonArray builtin_overrides;
    builtin_overrides.ensure_capacity(m_builtin_search_engine_overrides.size());
    for (auto const& engine : m_builtin_search_engine_overrides)
        builtin_overrides.must_append(serialize_search_engine_record(engine, true));

    JsonObject search_engine;
    if (!custom_search_engines.is_empty())
        search_engine.set(SEARCH_ENGINE_CUSTOM_KEY, move(custom_search_engines));
    if (!builtin_overrides.is_empty())
        search_engine.set(SEARCH_ENGINE_BUILTIN_OVERRIDES_KEY, move(builtin_overrides));
    if (!m_removed_builtin_search_engine_ids.is_empty()) {
        JsonArray removed_builtins;
        for (auto const& id : m_removed_builtin_search_engine_ids)
            removed_builtins.must_append(id);
        search_engine.set(SEARCH_ENGINE_REMOVED_BUILTINS_KEY, move(removed_builtins));
    }
    search_engine.set(SEARCH_ENGINE_SELECTION_KEY, m_search_engine_settings.engine.has_value() ? JsonValue(m_search_engine_settings.engine->name) : JsonValue {});
    search_engine.set("defaultEngineId"sv, m_search_engine_settings.engine.has_value() ? JsonValue(m_search_engine_settings.engine->id) : JsonValue {});
    search_engine.set(SEARCH_ENGINE_PRIVATE_ID_KEY, m_search_engine_settings.private_engine_id.has_value() ? JsonValue(*m_search_engine_settings.private_engine_id) : JsonValue {});
    search_engine.set(SEARCH_ENGINE_LAST_SELECTED_ID_KEY, m_search_engine_settings.last_selected_engine_id.has_value() ? JsonValue(*m_search_engine_settings.last_selected_engine_id) : JsonValue {});
    search_engine.set(SEARCH_ENGINE_IMAGE_ID_KEY, m_search_engine_settings.image_engine_id.has_value() ? JsonValue(*m_search_engine_settings.image_engine_id) : JsonValue {});
    search_engine.set(SEARCH_ADDRESS_ENABLED_KEY, m_search_engine_settings.address_search_enabled);
    search_engine.set(SEARCH_ADDRESS_SUGGESTIONS_KEY, m_search_engine_settings.address_suggestions_enabled);
    search_engine.set(SEARCH_DIRECT_SITE_SUGGESTIONS_KEY, m_search_engine_settings.direct_site_suggestions_enabled);
    search_engine.set(SEARCH_SUGGESTIONS_ENABLED_KEY, m_search_engine_settings.address_suggestions_enabled);
    search_engine.set(SEARCH_FIELD_SUGGESTIONS_KEY, m_search_engine_settings.search_field_suggestions_enabled);
    search_engine.set(SEARCH_SUGGESTIONS_NICKNAME_KEY, m_search_engine_settings.search_suggestions_require_nickname);
    search_engine.set(SEARCH_FIELD_ENABLED_KEY, m_search_engine_settings.search_field_enabled);
    search_engine.set(SEARCH_FIELD_BUTTON_KEY, m_search_engine_settings.search_field_is_button);
    search_engine.set(SEARCH_SHOW_NICKNAME_KEY, m_search_engine_settings.show_engine_nickname);
    search_engine.set(SEARCH_ALWAYS_NEW_TAB_KEY, m_search_engine_settings.always_search_in_new_tab);
    search_engine.set(SEARCH_SHOW_ICON_KEY, m_search_engine_settings.show_engine_icon);
    search_engine.set(SEARCH_DASHBOARD_FIELD_KEY, m_search_engine_settings.search_field_on_dashboard);
    search_engine.set(SEARCH_KEEP_LAST_ENGINE_KEY, m_search_engine_settings.keep_last_selected_engine);
    search_engine.set(SEARCH_RETAIN_TEXT_KEY, m_search_engine_settings.retain_typed_search_text);
    search_engine.set(SEARCH_SELECTION_BACKGROUND_KEY, m_search_engine_settings.search_selection_in_background);
    search_engine.set(SEARCH_LOCAL_BOOKMARKS_ENABLED_KEY, m_search_engine_settings.bookmarks_shortcut.enabled);
    search_engine.set(SEARCH_LOCAL_BOOKMARKS_NICKNAME_KEY, m_search_engine_settings.bookmarks_shortcut.nickname.is_empty() ? "bookmarks"sv : m_search_engine_settings.bookmarks_shortcut.nickname);
    search_engine.set(SEARCH_LOCAL_HISTORY_ENABLED_KEY, m_search_engine_settings.history_shortcut.enabled);
    search_engine.set(SEARCH_LOCAL_HISTORY_NICKNAME_KEY, m_search_engine_settings.history_shortcut.nickname.is_empty() ? "history"sv : m_search_engine_settings.history_shortcut.nickname);
    search_engine.set(SEARCH_LOCAL_TABS_ENABLED_KEY, m_search_engine_settings.tabs_shortcut.enabled);
    search_engine.set(SEARCH_LOCAL_TABS_NICKNAME_KEY, m_search_engine_settings.tabs_shortcut.nickname.is_empty() ? "tabs"sv : m_search_engine_settings.tabs_shortcut.nickname);
    search_engine.set(SEARCH_SUGGESTIONS_ENABLED_KEY, m_search_engine_settings.address_suggestions_enabled || m_search_engine_settings.suggestions);
    settings.set(SEARCH_ENGINE_KEY, move(search_engine));

    auto save_site_setting = [&](AutoplaySiteSetting const& site_setting, StringView key) {
        JsonArray site_filters;
        site_filters.ensure_capacity(site_setting.site_filters.size());

        for (auto const& [filter, policy] : site_setting.site_filters) {
            JsonObject site_filter;
            site_filter.set(SITE_SETTING_FILTER_KEY, filter);
            site_filter.set(SITE_SETTING_POLICY_KEY, MUST(Web::HTML::autoplay_policy_to_string(policy).to_utf8()));
            site_filters.must_append(move(site_filter));
        }

        JsonObject setting;
        setting.set(SITE_SETTING_POLICY_KEY, MUST(Web::HTML::autoplay_policy_to_string(site_setting.policy).to_utf8()));
        setting.set(SITE_SETTING_SITE_FILTERS_KEY, move(site_filters));

        settings.set(key, move(setting));
    };

    save_site_setting(m_autoplay, AUTOPLAY_KEY);

    for (auto name : Web::Permissions::PERMISSION_NAMES) {
        JsonObject setting;
        setting.set(SITE_SETTING_POLICY_KEY, permission_policy(name) == PermissionPolicy::Block ? "block"_string : "ask"_string);
        settings.set(Web::Permissions::to_string(name), move(setting));
    }

    settings.set(GLOBAL_PRIVACY_CONTROL_KEY, m_global_privacy_control == GlobalPrivacyControl::Yes);
    settings.set(CRASH_REPORT_SENDING_KEY, crash_report_sending_to_string(m_crash_report_sending));

    JsonObject background_network_features;
    background_network_features.set(CONTENT_BLOCKER_SUBSCRIPTION_UPDATES_KEY, m_filter_list_updates_enabled);
#if defined(LADYBIRD_HAS_UPDATE_CHECK)
    background_network_features.set(UPDATE_CHECKS_KEY, m_update_checks_enabled);
#endif

    JsonObject background_networking;
    background_networking.set(BACKGROUND_NETWORKING_ENABLED_KEY, m_background_networking_enabled);
    background_networking.set(BACKGROUND_NETWORKING_FEATURES_KEY, move(background_network_features));
    settings.set(BACKGROUND_NETWORKING_KEY, move(background_networking));

    JsonArray disabled_sites;
    disabled_sites.ensure_capacity(m_content_blocker_disabled_sites.size());
    for (auto const& host : m_content_blocker_disabled_sites)
        disabled_sites.must_append(host);

    JsonObject built_in_content_blocker_lists;
    JsonArray custom_content_blocker_subscriptions;
    JsonArray local_content_blocker_lists;
    for (auto const& list : m_content_blocker_lists) {
        if (list.built_in) {
            built_in_content_blocker_lists.set(list.identifier, list.enabled);
            continue;
        }
        JsonObject object;
        object.set(CONTENT_BLOCKER_IDENTIFIER_KEY, list.identifier);
        object.set(CONTENT_BLOCKER_ENABLED_KEY, list.enabled);
        if (list.url.has_value()) {
            object.set(CONTENT_BLOCKER_URL_KEY, list.url->serialize());
            custom_content_blocker_subscriptions.must_append(move(object));
        } else {
            object.set(CONTENT_BLOCKER_NAME_KEY, list.name);
            local_content_blocker_lists.must_append(move(object));
        }
    }

    JsonObject content_blockers;
    content_blockers.set(CONTENT_BLOCKER_ENABLED_KEY, m_content_blocker_enabled);
    for (auto const& [key, field] : content_blocker_preference_fields)
        content_blockers.set(key, m_content_blocker_preferences.*field);
    content_blockers.set(CONTENT_BLOCKER_DISABLED_SITES_KEY, move(disabled_sites));
    content_blockers.set(CONTENT_BLOCKER_BUILT_IN_LISTS_KEY, move(built_in_content_blocker_lists));
    content_blockers.set(CONTENT_BLOCKER_CUSTOM_SUBSCRIPTIONS_KEY, move(custom_content_blocker_subscriptions));
    content_blockers.set(CONTENT_BLOCKER_LOCAL_LISTS_KEY, move(local_content_blocker_lists));
    content_blockers.set(CONTENT_BLOCKER_CUSTOM_FILTERS_KEY, m_custom_content_blocker_filters);
    content_blockers.set(CONTENT_BLOCKER_DYNAMIC_RULES_KEY, m_dynamic_content_blocking_rules);
    JsonArray social_embed_tags;
    for (auto tag : { ContentBlockerSocialEmbedTag::Facebook, ContentBlockerSocialEmbedTag::Twitter, ContentBlockerSocialEmbedTag::LinkedIn }) {
        if (content_blocker_social_embed_tag_enabled(tag))
            social_embed_tags.must_append(content_blocker_social_embed_tag_name(tag));
    }
    content_blockers.set(CONTENT_BLOCKER_SOCIAL_EMBED_TAGS_KEY, move(social_embed_tags));
    settings.set(CONTENT_BLOCKERS_KEY, move(content_blockers));
    JsonObject customization_sites = m_customization_site_extension_fields;
    JsonArray disabled_script_sites;
    disabled_script_sites.ensure_capacity(m_customization_site_settings.disabled_script_sites.size());
    for (auto const& host : m_customization_site_settings.disabled_script_sites)
        disabled_script_sites.must_append(host);
    JsonArray disabled_style_sites;
    disabled_style_sites.ensure_capacity(m_customization_site_settings.disabled_style_sites.size());
    for (auto const& host : m_customization_site_settings.disabled_style_sites)
        disabled_style_sites.must_append(host);
    customization_sites.set(CUSTOMIZATION_DISABLED_SCRIPT_SITES_KEY, move(disabled_script_sites));
    customization_sites.set(CUSTOMIZATION_DISABLED_STYLE_SITES_KEY, move(disabled_style_sites));
    settings.set(CUSTOMIZATION_SITES_KEY, move(customization_sites));


    // dnsSettings :: ({ mode: "system" } | { mode: "custom", server: string, port: u16, type: "udp" | "tls" | "https", path?: string, auto: bool, forciblyEnabled: bool, dnssec: bool })
    //                & { exceptions: [string], proxy?: { server: string, resolvesAllHostnames: bool } }
    // The path is where a server of type "https" takes queries.
    JsonObject dns_settings;
    m_dns_settings.visit(
        [&](SystemDNS) {
            dns_settings.set("mode"sv, "system"sv);
        },
        [&](DNSOverTLS const& dot) {
            dns_settings.set("mode"sv, "custom"sv);
            dns_settings.set("server"sv, dot.server_address.view());
            dns_settings.set("port"sv, dot.port);
            dns_settings.set("type"sv, "tls"sv);
            dns_settings.set("dnssec"sv, dot.validate_dnssec_locally);
            dns_settings.set("forciblyEnabled"sv, m_dns_override_by_command_line);
        },
        [&](DNSOverUDP const& dns) {
            dns_settings.set("mode"sv, "custom"sv);
            dns_settings.set("server"sv, dns.server_address.view());
            dns_settings.set("port"sv, dns.port);
            dns_settings.set("type"sv, "udp"sv);
            dns_settings.set("dnssec"sv, dns.validate_dnssec_locally);
            dns_settings.set("forciblyEnabled"sv, m_dns_override_by_command_line);
        },
        [&](DNSOverHTTPS const& doh) {
            dns_settings.set("mode"sv, "custom"sv);
            dns_settings.set("server"sv, doh.server_address.view());
            dns_settings.set("port"sv, doh.port);
            dns_settings.set("type"sv, "https"sv);
            dns_settings.set("path"sv, doh.path.view());
            dns_settings.set("dnssec"sv, doh.validate_dnssec_locally);
            dns_settings.set("forciblyEnabled"sv, m_dns_override_by_command_line);
        });

    if (!m_dns_settings.has<SystemDNS>())
        dns_settings.set("auto"sv, m_dns_settings_are_automatic);

    JsonArray dns_exceptions;
    for (auto const& domain : m_dns_exceptions)
        dns_exceptions.must_append(domain);
    dns_settings.set("exceptions"sv, move(dns_exceptions));

    // Proxy-side resolution bypasses our DNS server and DNSSEC settings.
    // Settings exist without an application in tests, which have no proxies to speak of.
    HTTP::ProxyConfiguration proxy_configuration;
    if (Application::is_initialized())
        proxy_configuration = Application::request_server_options().proxy_configuration;
    auto resolves_hostnames = [](Optional<HTTP::Proxy> const& proxy) { return proxy.has_value() && proxy->resolves_hostnames(); };
    if (resolves_hostnames(proxy_configuration.http_proxy()) || resolves_hostnames(proxy_configuration.https_proxy())) {
        auto const& proxy = resolves_hostnames(proxy_configuration.https_proxy()) ? *proxy_configuration.https_proxy() : *proxy_configuration.http_proxy();

        JsonObject proxy_settings;
        proxy_settings.set("server"sv, MUST(proxy.host.contains(':') ? String::formatted("[{}]:{}", proxy.host, proxy.port) : String::formatted("{}:{}", proxy.host, proxy.port)));
        proxy_settings.set("resolvesAllHostnames"sv, resolves_hostnames(proxy_configuration.http_proxy()) && resolves_hostnames(proxy_configuration.https_proxy()));
        dns_settings.set("proxy"sv, move(proxy_settings));
    }

    settings.set(DNS_SETTINGS_KEY, move(dns_settings));

    JsonObject config_variables;
    for (auto const& variable : config_variable_definitions())
        config_variables.set(variable.name, m_config_variables[static_cast<size_t>(variable.id)]);
    settings.set(CONFIG_VARIABLES_KEY, move(config_variables));

    return settings;
}

ErrorOr<void> Settings::complete_first_run()
{
    auto was_complete = m_first_run_complete;
    m_first_run_complete = true;
    auto candidate = serialize_json();
    auto result = write_settings_file(candidate);
    if (result.is_error()) {
        m_first_run_complete = was_complete;
        return result.release_error();
    }
    return {};
}

WindowSettings Settings::parse_window_settings(JsonValue const& settings)
{
    if (!settings.is_object())
        return {};

    WindowSettings window_settings;

    if (auto position = settings.as_object().get_object(WINDOW_POSITION_KEY); position.has_value()) {
        auto x = position->get_integer<i32>(WINDOW_X_KEY);
        auto y = position->get_integer<i32>(WINDOW_Y_KEY);
        if (x.has_value() && y.has_value())
            window_settings.position = Gfx::IntPoint { *x, *y };
    }

    if (auto size = settings.as_object().get_object(WINDOW_SIZE_KEY); size.has_value()) {
        auto width = size->get_integer<i32>(WINDOW_WIDTH_KEY);
        auto height = size->get_integer<i32>(WINDOW_HEIGHT_KEY);
        if (width.has_value() && height.has_value() && *width > 0 && *height > 0)
            window_settings.size = Gfx::IntSize { *width, *height };
    }

    if (auto maximized = settings.as_object().get_bool(WINDOW_MAXIMIZED_KEY); maximized.has_value())
        window_settings.maximized = *maximized;

    return window_settings;
}

void Settings::set_window_settings(WindowSettings window_settings)
{
    m_window_settings = move(window_settings);
    persist_settings();
}

URL::URL const& Settings::default_new_tab_page_url()
{
    return URL::about_newtab();
}

void Settings::set_new_tab_page_url(URL::URL new_tab_page_url)
{
    auto startup = m_startup_settings;
    startup.new_tab_page_mode = NewTabPageMode::Specific;
    startup.specific_new_tab_page_url = move(new_tab_page_url);
    set_startup_settings(move(startup));
}

bool Settings::is_builtin_new_tab_page(URL::URL const& url) const
{
    if (url.scheme() != "about"sv)
        return false;
    if (url == URL::about_newtab())
        return true;
    // Web content can write into about:blank and about:srcdoc, so a page there may not be empty, even when one of them
    // is chosen as the new tab page.
    if (url.serialize_path().is_one_of("blank"sv, "srcdoc"sv))
        return false;
    return url == m_new_tab_page_url;
}

void Settings::set_restore_previous_session(bool restore_previous_session)
{
    auto startup = m_startup_settings;
    startup.mode = restore_previous_session ? StartupMode::LastSession : StartupMode::StartPage;
    set_startup_settings(move(startup));
}

void Settings::set_startup_settings(StartupSettings startup)
{
    if (!startup_url_is_acceptable(startup.homepage_url))
        startup.homepage_url = m_new_tab_page_url;
    if (!startup_url_is_acceptable(startup.start_page_url))
        startup.start_page_url = m_new_tab_page_url;
    Vector<URL::URL> valid_urls;
    valid_urls.ensure_capacity(min(startup.startup_urls.size(), MAX_STARTUP_URLS));
    for (auto const& url : startup.startup_urls) {
        if (valid_urls.size() >= MAX_STARTUP_URLS)
            break;
        if (startup_url_is_acceptable(url))
            valid_urls.append(url);
    }
    startup.startup_urls = move(valid_urls);
    if (startup.mode == StartupMode::SpecificPages && startup.startup_urls.is_empty())
        startup.mode = StartupMode::StartPage;
    if (!startup_url_is_acceptable(startup.specific_new_tab_page_url))
        startup.specific_new_tab_page_url = default_startup_url();
    auto previous_new_tab_page_url = m_new_tab_page_url;
    m_startup_settings = move(startup);
    m_new_tab_page_url = effective_new_tab_page_url(m_startup_settings);
    m_restore_previous_session = m_startup_settings.mode == StartupMode::LastSession;
    persist_settings();

    for (auto& observer : m_observers) {
        observer.restore_previous_session_changed();
        if (previous_new_tab_page_url != m_new_tab_page_url)
            observer.new_tab_page_url_changed();
    }
}

Vector<String> Settings::parse_json_languages(JsonValue const& languages)
{
    if (!languages.is_array())
        return Web::default_preferred_languages();

    Vector<String> parsed_languages;
    parsed_languages.ensure_capacity(languages.as_array().size());

    languages.as_array().for_each([&](JsonValue const& language) {
        if (language.is_string() && Unicode::is_locale_available(language.as_string()))
            parsed_languages.append(language.as_string());
    });

    if (parsed_languages.is_empty())
        return Web::default_preferred_languages();

    return parsed_languages;
}

void Settings::set_languages(Vector<String> languages)
{
    m_languages = move(languages);
    persist_settings();

    for (auto& observer : m_observers)
        observer.languages_changed();
}

void Settings::set_translation_prefers_higher_quality(bool translation_prefers_higher_quality)
{
    m_translation_prefers_higher_quality = translation_prefers_higher_quality;
    persist_settings();
}

StartupSettings Settings::parse_startup_settings(JsonValue const& settings, StartupSettings startup)
{
    if (!settings.is_object())
        return startup;

    auto const& object = settings.as_object();
    if (auto mode = object.get_string(STARTUP_MODE_KEY); mode.has_value()) {
        if (auto parsed = startup_mode_from_string(*mode); parsed.has_value())
            startup.mode = *parsed;
    }
    auto parse_url = [](Optional<String const&> const& serialized, URL::URL& destination) {
        if (!serialized.has_value() || serialized->bytes().size() > MAX_STARTUP_URL_BYTES)
            return;
        if (auto parsed = URL::Parser::basic_parse(*serialized); parsed.has_value() && startup_url_is_acceptable(*parsed))
            destination = parsed.release_value();
    };
    parse_url(object.get_string(HOMEPAGE_URL_KEY), startup.homepage_url);
    parse_url(object.get_string(START_PAGE_URL_KEY), startup.start_page_url);
    if (auto urls = object.get_array(STARTUP_URLS_KEY); urls.has_value()) {
        Vector<URL::URL> parsed_urls;
        parsed_urls.ensure_capacity(min(urls->size(), MAX_STARTUP_URLS));
        urls->for_each([&](JsonValue const& value) {
            if (parsed_urls.size() >= MAX_STARTUP_URLS || !value.is_string() || value.as_string().bytes().size() > MAX_STARTUP_URL_BYTES)
                return;
            if (auto parsed = URL::Parser::basic_parse(value.as_string()); parsed.has_value() && startup_url_is_acceptable(*parsed))
                parsed_urls.append(parsed.release_value());
        });
        startup.startup_urls = move(parsed_urls);
    }
    if (auto lazy = object.get_bool(LAZY_RESTORE_TABS_KEY); lazy.has_value())
        startup.lazy_restore_tabs = *lazy;
    if (auto mode = object.get_string(NEW_TAB_PAGE_MODE_KEY); mode.has_value()) {
        if (auto parsed = new_tab_page_mode_from_string(*mode); parsed.has_value())
            startup.new_tab_page_mode = *parsed;
    }
    parse_url(object.get_string(SPECIFIC_NEW_TAB_PAGE_URL_KEY), startup.specific_new_tab_page_url);
    if (startup.mode == StartupMode::SpecificPages && startup.startup_urls.is_empty())
        startup.mode = StartupMode::StartPage;
    return startup;
}

Optional<String> Appearance::effective_browser_font_family() const
{
    if (browser_font_family.has_value()) {
        if (browser_font_family->is_empty())
            return {};
        return browser_font_family;
    }
    if (color_theme == ColorTheme::OpenClank)
        return "Comic Clank"_string;
    return {};
}

Appearance Settings::parse_appearance(JsonValue const& settings)
{
    if (!settings.is_object())
        return {};

    Appearance appearance;

    if (auto show_all_tabs_button = settings.as_object().get_bool(SHOW_ALL_TABS_BUTTON_KEY); show_all_tabs_button.has_value())
        appearance.show_all_tabs_button = *show_all_tabs_button;
    if (auto show_sidebar_button = settings.as_object().get_bool(SHOW_SIDEBAR_BUTTON_KEY); show_sidebar_button.has_value())
        appearance.show_sidebar_button = *show_sidebar_button;
    if (auto show_home_button = settings.as_object().get_bool(SHOW_HOME_BUTTON_KEY); show_home_button.has_value())
        appearance.show_home_button = *show_home_button;
    if (auto show_menu_bar = settings.as_object().get_bool(SHOW_MENU_BAR_KEY); show_menu_bar.has_value())
        appearance.show_menu_bar = *show_menu_bar;
    if (auto always_show_scrollbars = settings.as_object().get_bool(ALWAYS_SHOW_SCROLLBARS_KEY); always_show_scrollbars.has_value())
        appearance.always_show_scrollbars = *always_show_scrollbars;
    auto parse_upscaling = [&](StringView key, StringView legacy_key, bool is_video) {
        auto const& object = settings.as_object();
        if (!object.has(key))
            return object.get_bool(legacy_key).value_or(false) ? UpscalingAlgorithm::Fsr1 : UpscalingAlgorithm::Off;
        auto value = object.get_u32(key).value_or(0);
        if (value > to_underlying(UpscalingAlgorithm::MetalFxSpatial) || (!is_video && value == to_underlying(UpscalingAlgorithm::RtxVideo)))
            return UpscalingAlgorithm::Off;
        return static_cast<UpscalingAlgorithm>(value);
    };
    appearance.vsync = settings.as_object().get_bool("vsync"sv).value_or(true);
    auto cap = settings.as_object().get_u32("fpsCap"sv).value_or(0);
    if (cap <= Appearance::timer_fps)
        appearance.fps_cap = cap;
    appearance.video_frame_generation = settings.as_object().get_bool("videoFrameGeneration"sv).value_or(false);
    appearance.video_upscaling = parse_upscaling(VIDEO_UPSCALING_KEY, FSR_VIDEO_UPSCALING_KEY, true);
    appearance.canvas_upscaling = parse_upscaling(CANVAS_UPSCALING_KEY, FSR_CANVAS_UPSCALING_KEY, false);

    if (auto show_bookmarks_bar = settings.as_object().get_string(SHOW_BOOKMARKS_BAR_KEY); show_bookmarks_bar.has_value()) {
        if (auto parsed = bookmarks_bar_position_from_string(*show_bookmarks_bar); parsed.has_value())
            appearance.show_bookmarks_bar = *parsed;
    }
    if (auto only_on_new_tab = settings.as_object().get_bool(BOOKMARKS_BAR_ONLY_ON_NEW_TAB_KEY); only_on_new_tab.has_value())
        appearance.bookmarks_bar_only_on_new_tab = *only_on_new_tab;
    if (auto interface_theme = settings.as_object().get_string(INTERFACE_THEME_KEY); interface_theme.has_value()) {
        if (auto parsed = theme_preference_from_string(*interface_theme); parsed.has_value())
            appearance.interface_theme = *parsed;
    }
    if (auto website_color_scheme = settings.as_object().get_string(WEBSITE_COLOR_SCHEME_KEY); website_color_scheme.has_value()) {
        if (auto parsed = theme_preference_from_string(*website_color_scheme); parsed.has_value())
            appearance.website_color_scheme = *parsed;
    }
    if (auto color_theme = settings.as_object().get_string(COLOR_THEME_KEY); color_theme.has_value()) {
        if (auto parsed = color_theme_from_string(*color_theme); parsed.has_value() && *parsed != ColorTheme::Neutral)
            appearance.color_theme = *parsed;
    }
    if (auto reduced_emojis = settings.as_object().get_bool(REDUCED_EMOJIS_KEY); reduced_emojis.has_value())
        appearance.reduced_emojis = *reduced_emojis;
    if (auto density = settings.as_object().get_string(UI_DENSITY_KEY); density.has_value()) {
        if (*density == "compact"sv)
            appearance.density = BrowserUIDensity::Compact;
        else if (*density == "regular"sv)
            appearance.density = BrowserUIDensity::Regular;
    }
    if (auto compact_titles = settings.as_object().get_bool(COMPACT_TAB_TITLES_KEY); compact_titles.has_value())
        appearance.compact_tab_titles = *compact_titles;
    if (auto family = settings.as_object().get_string(BROWSER_FONT_FAMILY_KEY); family.has_value()
        && family->bytes().size() <= MAX_BROWSER_FONT_FAMILY_BYTES)
        appearance.browser_font_family = *family;
    if (auto size = settings.as_object().get_integer<u8>(BROWSER_FONT_SIZE_KEY); size.has_value() && *size >= 10 && *size <= 24)
        appearance.browser_font_size = *size;
    if (auto roundness = settings.as_object().get_integer<u8>(CHROME_ROUNDNESS_KEY); roundness.has_value() && *roundness <= 100)
        appearance.chrome_roundness = *roundness;
    // Legacy profiles have only a numeric roundness. Preserve a deliberate custom value.
    appearance.specify_edge_hardness = settings.as_object().get_bool(SPECIFY_EDGE_HARDNESS_KEY).value_or(appearance.chrome_roundness != 50);
    appearance.mac_window_control_style = settings.as_object().get_bool(MAC_WINDOW_CONTROL_STYLE_KEY);
    appearance.mac_window_controls_on_left = settings.as_object().get_bool(MAC_WINDOW_CONTROLS_ON_LEFT_KEY);
    if (auto low_motion = settings.as_object().get_bool(LOW_MOTION_KEY); low_motion.has_value())
        appearance.low_motion = *low_motion;
    if (auto brand_band_below_tabs = settings.as_object().get_bool(BRAND_BAND_BELOW_TABS_KEY); brand_band_below_tabs.has_value())
        appearance.brand_band_below_tabs = *brand_band_below_tabs;
    if (auto show_status_bar = settings.as_object().get_bool(SHOW_STATUS_BAR_KEY); show_status_bar.has_value())
        appearance.show_status_bar = *show_status_bar;

    if (auto background = settings.as_object().get_object(NEW_TAB_BACKGROUND_KEY); background.has_value()) {
        NewTabBackground parsed;
        auto base_color = background->get_string("baseColor"sv);
        if (base_color.has_value() && (base_color->is_empty() || (base_color->bytes().size() == 7 && base_color->bytes()[0] == '#' && all_of(base_color->bytes().slice(1), [](u8 ch) { return is_ascii_hex_digit(ch); }))))
            parsed.base_color = base_color->to_ascii_lowercase();
        parsed.enabled = background->get_bool("enabled"sv).value_or(false);
        if (auto pattern = background->get_string("pattern"sv); pattern.has_value()) {
            static constexpr Array<StringView, 19> supported_patterns {
                "none"sv, "dots"sv, "clanker-routefield"sv, "clanker-kene-weave"sv,
                "clanker-signal-weave"sv, "clanker-lcars"sv, "clanker-gem-drift"sv,
                "clanker-emoji-drift"sv, "clanker-matrix-rain"sv, "clanker-emoji-rain"sv,
                "clanker-starfield"sv, "clanker-blueprint"sv, "synapse"sv, "rain"sv, "constellations"sv,
                "perlin-flow"sv, "petals"sv, "sparkles"sv, "embers"sv,
            };
            if (supported_patterns.contains_slow(*pattern))
                parsed.pattern = *pattern;
            else {
                parsed.pattern = "none"_string;
                parsed.enabled = false;
            }
        }
        if (auto color = background->get_string("color"sv); color.has_value() && (color->is_empty() || (color->bytes().size() == 7 && color->bytes()[0] == '#' && all_of(color->bytes().slice(1), [](u8 ch) { return is_ascii_hex_digit(ch); }))))
            parsed.color = color->to_ascii_lowercase();
        if (auto intensity = background->get_double_with_precision_loss("intensity"sv); intensity.has_value() && std::isfinite(*intensity) && *intensity >= 0 && *intensity <= 1)
            parsed.intensity = *intensity;
        if (auto size = background->get_double_with_precision_loss("size"sv); size.has_value() && std::isfinite(*size) && *size >= 0.25 && *size <= 3)
            parsed.size = *size;
        auto serialized_background = background->serialized();
        if (serialized_background.bytes().size() <= MAX_NEW_TAB_BACKGROUND_BYTES) {
            if (auto controls = background->get_object("controls"sv); controls.has_value())
                parsed.controls = normalize_background_controls(*controls);
        }
        appearance.new_tab_background = move(parsed);
    }

    return appearance;
}

void Settings::set_appearance(Appearance appearance)
{
    // Only an explicit preset change installs defaults. Loading a saved profile
    // or changing another preference must leave custom scenes alone.
    if (m_appearance.color_theme != appearance.color_theme) {
        if (auto preset = theme_preset(appearance.color_theme); preset.has_value()) {
            appearance.interface_theme = preset->dark ? ThemePreference::Dark : ThemePreference::Light;
            NewTabBackground background;
            background.enabled = preset->pattern != "none"sv;
            background.pattern = MUST(String::from_utf8(preset->pattern));
            background.color = MUST(String::formatted("#{:06x}", preset->effect));
            background.intensity = preset->intensity;
            background.size = 1;
            appearance.new_tab_background = move(background);
        } else if (appearance.color_theme == ColorTheme::OpenClank) {
            appearance.reduced_emojis = false;
            NewTabBackground background;
            background.enabled = true;
            bool light = appearance.interface_theme == ThemePreference::Light;
            background.pattern = light ? "clanker-kene-weave"_string : "clanker-signal-weave"_string;
            background.color = light ? "#2469d8"_string : "#62c7e8"_string;
            background.intensity = light ? 0.25 : 0.2;
            if (light) {
                JsonObject weave;
                weave.set("snakeCount"sv, 7);
                background.controls.set("clanker-kene-weave"sv, move(weave));
            }
            appearance.new_tab_background = move(background);
        }
    }
    if (appearance.new_tab_background.has_value())
        appearance.new_tab_background->controls = normalize_background_controls(appearance.new_tab_background->controls);
    m_appearance = appearance;
    persist_settings();

    for (auto& observer : m_observers)
        observer.appearance_changed();
}

ContentSettings Settings::parse_content_settings(JsonValue const& settings)
{
    ContentSettings content_settings;
    content_settings.force_dark_options = default_force_dark_options();
    if (!settings.is_object())
        return content_settings;

    if (auto default_zoom_level_factor = settings.as_object().get_double_with_precision_loss(DEFAULT_ZOOM_LEVEL_FACTOR_KEY); default_zoom_level_factor.has_value())
        content_settings.default_zoom_level_factor = *default_zoom_level_factor;
    if (auto zoom_per_host = settings.as_object().get_object(ZOOM_PER_HOST_KEY); zoom_per_host.has_value()) {
        zoom_per_host->for_each_member([&](auto const& host, JsonValue const& value) {
            if (auto zoom_level = value.get_double_with_precision_loss(); zoom_level.has_value())
                content_settings.zoom_per_host.set(host, *zoom_level);
        });
    }
    if (auto enable_force_dark = settings.as_object().get_bool(ENABLE_FORCE_DARK_KEY); enable_force_dark.has_value())
        content_settings.enable_force_dark = *enable_force_dark;

    if (auto options = settings.as_object().get_object(FORCE_DARK_OPTIONS_KEY); options.has_value()) {
        if (auto normalized = normalize_force_dark_options(*options); normalized.has_value())
            content_settings.force_dark_options = normalized.release_value();
        else
            warnln("Invalid stored force-dark options; using defaults");
    }

    if (auto per_host = settings.as_object().get_object(FORCE_DARK_PER_HOST_KEY); per_host.has_value()) {
        per_host->for_each_member([&](auto const& host, JsonValue const& value) {
            if (!host.is_empty() && value.is_bool())
                content_settings.force_dark_per_host.set(host, value.as_bool());
        });
    }

    if (auto per_host = settings.as_object().get_object(BACKGROUND_ONLY_PER_HOST_KEY); per_host.has_value()) {
        per_host->for_each_member([&](auto const& host, JsonValue const& value) {
            if (value.is_bool() && value.as_bool() && content_settings.force_dark_per_host.get(host) == false)
                content_settings.background_only_per_host.set(host);
        });
    }
    auto parse_selector_map = [&](StringView key, auto& map) {
        if (auto obj = settings.as_object().get_object(key); obj.has_value()) {
            obj->for_each_member([&](auto const& host, JsonValue const& value) {
                if (host.is_empty() || !value.is_array())
                    return;
                Vector<String> selectors;
                value.as_array().for_each([&](JsonValue const& sel) {
                    if (sel.is_string() && !sel.as_string().is_empty())
                        selectors.append(sel.as_string());
                });
                if (!selectors.is_empty())
                    map.set(host, move(selectors));
            });
        }
    };
    parse_selector_map(ELEMENT_BACKGROUND_SELECTORS_KEY, content_settings.element_background_selectors_per_host);
    parse_selector_map(ELEMENT_INVERT_SELECTORS_KEY, content_settings.element_invert_selectors_per_host);

    return content_settings;
}

void Settings::set_content_settings(ContentSettings content_settings)
{
    if (content_settings.force_dark_options.is_empty())
        content_settings.force_dark_options = m_content_settings.force_dark_options;
    m_content_settings = move(content_settings);
    persist_settings();

    for (auto& observer : m_observers)
        observer.content_settings_changed();
}

ErrorOr<void> Settings::set_force_dark_options(JsonObject const& options)
{
    auto normalized = normalize_force_dark_options(options);
    if (!normalized.has_value())
        return Error::from_string_literal("Invalid force-dark options");

    auto current = JsonValue { m_content_settings.force_dark_options };
    auto updated = JsonValue { *normalized };
    if (current.equals(updated))
        return {};

    m_content_settings.force_dark_options = normalized.release_value();
    persist_settings();
    for (auto& observer : m_observers)
        observer.content_settings_changed();
    return {};
}

bool Settings::force_dark_for_host(StringView host) const
{
    if (host.is_empty())
        return m_content_settings.enable_force_dark;
    return m_content_settings.force_dark_per_host.get(host).value_or(m_content_settings.enable_force_dark);
}

void Settings::reset_force_dark_for_host(String const& host, IsPrivate is_private)
{
    if (is_private == IsPrivate::Yes)
        reset_private_force_dark_for_host(host);
    else
        reset_host_setting(HostSetting::ForceDark, host);
}

void Settings::set_force_dark_for_host(String const& host, bool enabled)
{
    set_force_dark_for_host(host, enabled, IsPrivate::No);
}

bool Settings::background_only_for_host(StringView host, IsPrivate is_private) const
{
    if (is_private == IsPrivate::Yes && m_private_force_dark_per_host.contains(host))
        return m_private_background_only_per_host.contains(host);
    return m_content_settings.background_only_per_host.contains(host);
}

HashTable<String> Settings::background_only_hosts(IsPrivate is_private) const
{
    auto hosts = m_content_settings.background_only_per_host;
    if (is_private == IsPrivate::Yes) {
        for (auto const& entry : m_private_force_dark_per_host)
            hosts.remove(entry.key);
        for (auto const& host : m_private_background_only_per_host)
            hosts.set(host);
    }
    return hosts;
}

bool Settings::force_dark_for_host(StringView host, IsPrivate is_private) const
{
    if (is_private == IsPrivate::Yes) {
        if (auto enabled = m_private_force_dark_per_host.get(host); enabled.has_value())
            return *enabled;
    }
    return force_dark_for_host(host);
}

void Settings::set_force_dark_for_host(String const& host, bool enabled, IsPrivate is_private, bool background_only)
{
    auto& overrides = is_private == IsPrivate::Yes ? m_private_force_dark_per_host : m_content_settings.force_dark_per_host;
    auto& backgrounds = is_private == IsPrivate::Yes ? m_private_background_only_per_host : m_content_settings.background_only_per_host;
    if (background_only)
        enabled = false;
    if (host.is_empty() || (overrides.get(host) == enabled && backgrounds.contains(host) == background_only))
        return;
    overrides.set(host, enabled);
    if (background_only)
        backgrounds.set(host);
    else
        backgrounds.remove(host);
    if (is_private == IsPrivate::No)
        persist_settings();
    else if (on_private_force_dark_change)
        on_private_force_dark_change(host, enabled);
    for (auto& observer : m_observers)
        observer.content_settings_changed();
}

void Settings::toggle_site_element_style(StringView host, u8 mode, String const& selector)
{
    if (host.is_empty() || selector.is_empty() || (mode != 2 && mode != 3))
        return;
    auto& rules = mode == 3 ? m_content_settings.element_invert_selectors_per_host : m_content_settings.element_background_selectors_per_host;
    auto host_key = MUST(String::from_utf8(host));
    auto& selectors = rules.ensure(host_key);
    if (!selectors.remove_all_matching([&](auto const& saved) { return saved == selector; }))
        selectors.append(selector);
    if (selectors.is_empty())
        rules.remove(host_key);
    persist_settings();
    for (auto& observer : m_observers)
        observer.content_settings_changed();
}

void Settings::reset_site_element_styles(StringView host)
{
    auto removed_backgrounds = m_content_settings.element_background_selectors_per_host.remove(host);
    auto removed_inversions = m_content_settings.element_invert_selectors_per_host.remove(host);
    if (!removed_backgrounds && !removed_inversions)
        return;
    persist_settings();
    for (auto& observer : m_observers)
        observer.content_settings_changed();
}

HashMap<String, bool> Settings::force_dark_per_host(IsPrivate is_private) const
{
    auto per_host = m_content_settings.force_dark_per_host;
    if (is_private == IsPrivate::Yes) {
        for (auto const& [host, enabled] : m_private_force_dark_per_host)
            per_host.set(host, enabled);
    }
    return per_host;
}

void Settings::reset_private_force_dark_for_host(StringView host)
{
    m_private_background_only_per_host.remove(host);
    if (!m_private_force_dark_per_host.remove(host))
        return;
    if (on_private_force_dark_change)
        on_private_force_dark_change(MUST(String::from_utf8(host)), {});
    for (auto& observer : m_observers)
        observer.content_settings_changed();
}

double Settings::zoom_for_host(StringView host, IsPrivate is_private) const
{
    if (is_private == IsPrivate::Yes) {
        if (auto zoom_level = m_private_zoom_per_host.get(host); zoom_level.has_value())
            return *zoom_level;
    }
    return zoom_for_host(host);
}

void Settings::set_zoom_for_host(String const& host, double zoom_level, IsPrivate is_private)
{
    if (is_private == IsPrivate::No) {
        set_zoom_for_host(host, zoom_level);
        return;
    }
    if (host.is_empty() || m_private_zoom_per_host.get(host) == zoom_level)
        return;
    m_private_zoom_per_host.set(host, zoom_level);
    for (auto& observer : m_observers)
        observer.content_settings_changed();
}

void Settings::forget_private_host_settings()
{
    m_private_last_open_directory = {};

    m_private_force_dark_per_host.clear();
    m_private_background_only_per_host.clear();
    m_private_zoom_per_host.clear();
    if (on_private_host_settings_forgotten)
        on_private_host_settings_forgotten();
}

static constexpr auto site_element_background_css = "background: color-mix(in srgb, color-mix(in srgb, Canvas 92%, CanvasText 8%) 90%, transparent) !important; border: 1px solid color-mix(in srgb, CanvasText 20%, transparent) !important; border-radius: 1.1rem !important;"sv;
// A hue-preserving lightness flip, so the element reads as dark mode rather than the photo
// negative a plain invert() gives: whites go dark, darks go light, and a yellow highlight
// stays yellow instead of turning blue. The hue-rotate undoes the hue inversion that
// invert() applies to chromatic colours.
static constexpr auto site_element_invert_css = "filter: var(--gribble-picker-filter, invert(1) hue-rotate(180deg)) !important;"sv;

String Settings::site_element_styles_css(StringView host) const
{
    if (host.is_empty())
        return {};
    auto host_key = MUST(String::from_utf8(host));
    Utf16StringBuilder builder;
    auto append_rule = [&](Vector<String> const& selectors, StringView suffix, StringView declarations) {
        bool first = true;
        for (auto const& sel : selectors) {
            if (!first)
                builder.append_ascii(", "sv);
            auto sel_utf16 = Utf16String::from_utf8(sel);
            builder.append(sel_utf16.utf16_view());
            builder.append_ascii(suffix);
            first = false;
        }
        if (first)
            return;
        builder.append_ascii(" { "sv);
        builder.append_ascii(declarations);
        builder.append_ascii(" }\n"sv);
    };
    auto append_for_host = [&](auto const& map, StringView suffix, StringView declarations) {
        auto selectors = map.get(host_key);
        if (!selectors.has_value() || selectors->is_empty())
            return;
        append_rule(*selectors, suffix, declarations);
    };

    append_for_host(m_content_settings.element_background_selectors_per_host, ""sv, site_element_background_css);
    auto invert_selectors = m_content_settings.element_invert_selectors_per_host.get(host_key);
    if (invert_selectors.has_value() && !invert_selectors->is_empty()) {
        append_rule(*invert_selectors, ""sv, site_element_invert_css);
        constexpr auto media = ":is(img, video, canvas, iframe, svg)"sv;
        // Compensate at the first media boundary inside a pick, including when SVGs nest.
        for (auto const& selector : *invert_selectors) {
            auto media_selector = MUST(String::formatted(":is({0}) {1}:not(:is({0}) {1} *)", selector, media));
            append_rule({ move(media_selector) }, ""sv, site_element_invert_css);
        }
    }
    return builder.to_string().to_well_formed_utf8();
}

void Settings::reset_host_setting(HostSetting setting, Optional<StringView> host)
{
    auto reset = [&](auto& overrides) {
        if (host.has_value())
            return overrides.remove(*host);
        if (overrides.is_empty())
            return false;
        overrides.clear();
        return true;
    };

    auto changed = [&]() {
        switch (setting) {
        case HostSetting::Zoom:
            return reset(m_content_settings.zoom_per_host);
        case HostSetting::ForceDark:
            reset(m_content_settings.background_only_per_host);
            return reset(m_content_settings.force_dark_per_host);
        }
        VERIFY_NOT_REACHED();
    }();
    if (!changed)
        return;

    persist_settings();

    for (auto& observer : m_observers)
        observer.content_settings_changed();
}

double Settings::zoom_for_host(StringView host) const
{
    auto default_zoom_level_factor = m_content_settings.default_zoom_level_factor;
    if (host.is_empty())
        return default_zoom_level_factor;
    return m_content_settings.zoom_per_host.get(host).value_or(default_zoom_level_factor);
}

void Settings::set_zoom_for_host(String const& host, double zoom_level)
{
    if (host.is_empty())
        return;

    if (zoom_level == m_content_settings.default_zoom_level_factor) {
        if (!m_content_settings.zoom_per_host.remove(host))
            return;
    } else {
        if (m_content_settings.zoom_per_host.get(host) == zoom_level)
            return;
        m_content_settings.zoom_per_host.set(host, zoom_level);
    }

    persist_settings();

    for (auto& observer : m_observers)
        observer.content_settings_changed();
}

TabSettings Settings::parse_tab_settings(JsonValue const& settings, TabSettings fallback)
{
    if (!settings.is_object())
        return fallback;

    auto previous = fallback;
    TabSettings tab_settings = move(fallback);

    if (auto preset_name = settings.as_object().get_string(HORIZONTAL_TAB_MIN_WIDTH_PRESET_KEY); preset_name.has_value()) {
        if (auto preset = horizontal_tab_min_width_preset_from_string(*preset_name); preset.has_value())
            tab_settings.horizontal_tab_min_width_preset = *preset;
    }
    if (auto vertical_tabs_enabled = settings.as_object().get_bool(VERTICAL_TABS_ENABLED_KEY); vertical_tabs_enabled.has_value())
        tab_settings.vertical_tabs_enabled = *vertical_tabs_enabled;
    if (auto vertical_tabs_expanded = settings.as_object().get_bool(VERTICAL_TABS_EXPANDED_KEY); vertical_tabs_expanded.has_value())
        tab_settings.vertical_tabs_expanded = *vertical_tabs_expanded;
    if (auto separate_window = settings.as_object().get_bool(OPEN_SETTINGS_IN_NEW_WINDOW_KEY); separate_window.has_value())
        tab_settings.open_settings_in_new_window = *separate_window;
    if (auto vertical_tabs_expand_on_hover = settings.as_object().get_bool(VERTICAL_TABS_EXPAND_ON_HOVER_KEY); vertical_tabs_expand_on_hover.has_value())
        tab_settings.vertical_tabs_expand_on_hover = *vertical_tabs_expand_on_hover;
    if (auto vertical_tabs_position = settings.as_object().get_string(VERTICAL_TABS_POSITION_KEY); vertical_tabs_position.has_value()) {
        if (auto parsed_position = vertical_tabs_position_from_string(*vertical_tabs_position); parsed_position.has_value())
            tab_settings.vertical_tabs_position = *parsed_position;
    }
    if (auto vertical_tabs_expanded_width = settings.as_object().get_integer<u16>(VERTICAL_TABS_EXPANDED_WIDTH_KEY); vertical_tabs_expanded_width.has_value())
        tab_settings.vertical_tabs_expanded_width = *vertical_tabs_expanded_width;
    if (auto presentation = settings.as_object().get_string(TAB_STACK_PRESENTATION_KEY); presentation.has_value()) {
        if (*presentation == "accordion"sv)
            tab_settings.stack_presentation = TabStackPresentation::Accordion;
        else if (*presentation == "compact"sv)
            tab_settings.stack_presentation = TabStackPresentation::Compact;
        else
            tab_settings.stack_presentation = TabStackPresentation::TwoLevel;
    }
    if (auto enabled = settings.as_object().get_bool(AUTOMATIC_HIBERNATION_ENABLED_KEY); enabled.has_value())
        tab_settings.automatic_hibernation_enabled = *enabled;
    if (auto timeout = settings.as_object().get_integer<u32>(AUTOMATIC_HIBERNATION_TIMEOUT_MINUTES_KEY); timeout.has_value())
        tab_settings.automatic_hibernation_timeout_minutes = clamp(*timeout, TabSettings::minimum_automatic_hibernation_timeout_minutes, TabSettings::maximum_automatic_hibernation_timeout_minutes);
    if (auto sites = settings.as_object().get_array(HIBERNATION_SITE_EXCLUSIONS_KEY); sites.has_value()) {
        auto const count = min(sites->size(), MAX_HIBERNATION_SITE_EXCLUSIONS);
        for (size_t i = 0; i < count; ++i) {
            auto const& value = sites->at(i);
            if (!value.is_string())
                continue;
            auto const& raw_site = value.as_string();
            if (raw_site.bytes().size() > MAX_HIBERNATION_SITE_BYTES)
                continue;
            auto canonical_site = Web::canonical_content_blocking_host(raw_site);
            if (canonical_site.has_value())
                tab_settings.hibernation_site_exclusions.set(canonical_site.release_value());
        }
    }
    tab_settings.extension_side_panel_width = settings.as_object().get_integer<u16>(EXTENSION_SIDE_PANEL_WIDTH_KEY);
    if (auto everything_in_sidebar = settings.as_object().get_bool(EVERYTHING_IN_SIDEBAR_KEY); everything_in_sidebar.has_value())
        tab_settings.everything_in_sidebar = *everything_in_sidebar;
    if (auto inline_address_editing = settings.as_object().get_bool(INLINE_ADDRESS_EDITING_KEY); inline_address_editing.has_value())
        tab_settings.inline_address_editing = *inline_address_editing;
    if (auto minutes = settings.as_object().get_integer<u32>(DISCARD_HIDDEN_TABS_AFTER_MINUTES_KEY); minutes.has_value())
        tab_settings.discard_hidden_tabs_after_minutes = *minutes;
    if (auto tab_processes = settings.as_object().get_string(TAB_PROCESSES_KEY); tab_processes.has_value()) {
        if (auto parsed_tab_processes = tab_processes_from_string(*tab_processes); parsed_tab_processes.has_value())
            tab_settings.tab_processes = *parsed_tab_processes;
    }
    if (auto keep_spare_web_content_process = settings.as_object().get_bool(KEEP_SPARE_WEB_CONTENT_PROCESS_KEY); keep_spare_web_content_process.has_value())
        tab_settings.keep_spare_web_content_process = *keep_spare_web_content_process;

    if (auto tabs_on_top = settings.as_object().get_bool(TABS_ON_TOP_KEY); tabs_on_top.has_value())
        tab_settings.tabs_on_top = *tabs_on_top;
    if (auto position = settings.as_object().get_string(TAB_BAR_POSITION_KEY); position.has_value()) {
        if (auto parsed = tab_bar_position_from_string(*position); parsed.has_value())
            tab_settings.tab_bar_position = *parsed;
    }
    if (auto enabled = settings.as_object().get_bool(SHOW_TAB_CLOSE_BUTTON_KEY); enabled.has_value())
        tab_settings.show_tab_close_button = *enabled;
    if (auto enabled = settings.as_object().get_bool(RESERVE_TAB_CLOSE_SPACE_KEY); enabled.has_value())
        tab_settings.reserve_tab_close_space = *enabled;
    if (auto policy = settings.as_object().get_string(TAB_CLOSE_BUTTON_POLICY_KEY); policy.has_value()) {
        if (auto parsed = tab_close_button_policy_from_string(*policy); parsed.has_value())
            tab_settings.tab_close_button_policy = *parsed;
    }
    if (auto side = settings.as_object().get_string(TAB_CLOSE_BUTTON_SIDE_KEY); side.has_value()) {
        if (auto parsed = tab_close_button_side_from_string(*side); parsed.has_value())
            tab_settings.tab_close_button_side = *parsed;
    }
    if (auto overflow = settings.as_object().get_string(TAB_OVERFLOW_MODE_KEY); overflow.has_value()) {
        if (auto parsed = tab_overflow_mode_from_string(*overflow); parsed.has_value())
            tab_settings.tab_overflow_mode = *parsed;
    }
    if (auto width = settings.as_object().get_integer<u16>(ACTIVE_TAB_MINIMUM_WIDTH_KEY); width.has_value())
        tab_settings.active_tab_minimum_width = clamp(*width, static_cast<u16>(60), static_cast<u16>(480));
    if (auto enabled = settings.as_object().get_bool(LIMIT_TAB_WIDTH_KEY); enabled.has_value())
        tab_settings.limit_tab_width = *enabled;
    if (auto width = settings.as_object().get_integer<u16>(MAXIMUM_TAB_WIDTH_KEY); width.has_value())
        tab_settings.maximum_tab_width = *width;
    if (auto hidden = settings.as_object().get_bool(HIDE_PINNED_TAB_TITLES_KEY); hidden.has_value())
        tab_settings.hide_pinned_tab_titles = *hidden;
    if (auto alignment = settings.as_object().get_string(HORIZONTAL_TAB_ALIGNMENT_KEY); alignment.has_value()) {
        if (auto parsed = horizontal_tab_alignment_from_string(*alignment); parsed.has_value())
            tab_settings.horizontal_tab_alignment = *parsed;
    }
    if (auto compact = settings.as_object().get_bool(COMPACT_TAB_STYLE_KEY); compact.has_value())
        tab_settings.compact_tab_style = *compact;
    if (auto stacking = settings.as_object().get_bool(STACKING_ENABLED_KEY); stacking.has_value())
        tab_settings.stacking_enabled = *stacking;
    if (auto delay = settings.as_object().get_integer<u16>(STACKING_DROP_DELAY_MS_KEY); delay.has_value())
        tab_settings.stacking_drop_delay_ms = clamp(*delay, static_cast<u16>(100), static_cast<u16>(2000));
    if (auto current_stack = settings.as_object().get_bool(OPEN_NEW_TABS_IN_CURRENT_STACK_KEY); current_stack.has_value())
        tab_settings.open_new_tabs_in_current_stack = *current_stack;
    if (auto related = settings.as_object().get_bool(ACTIVATE_RELATED_TAB_ON_CLOSE_KEY); related.has_value())
        tab_settings.activate_related_tab_on_close = *related;
    if (auto policy = settings.as_object().get_string(CLOSE_TAB_ACTIVATION_POLICY_KEY); policy.has_value()) {
        if (auto parsed = close_tab_activation_policy_from_string(*policy); parsed.has_value())
            tab_settings.close_tab_activation_policy = *parsed;
    }
    if (auto focus = settings.as_object().get_bool(FOCUS_PAGE_ON_NEW_TAB_KEY); focus.has_value())
        tab_settings.focus_page_on_new_tab = *focus;
    if (auto position = settings.as_object().get_string(NEW_TAB_POSITION_KEY); position.has_value()) {
        if (auto parsed = new_tab_position_from_string(*position); parsed.has_value())
            tab_settings.new_tab_position = *parsed;
    }
    if (auto position = settings.as_object().get_string(DUPLICATE_TAB_POSITION_KEY); position.has_value()) {
        if (auto parsed = duplicate_tab_position_from_string(*position); parsed.has_value())
            tab_settings.duplicate_tab_position = *parsed;
    }
    if (auto policy = settings.as_object().get_string(TAB_LOAD_POLICY_KEY); policy.has_value()) {
        if (auto parsed = tab_load_policy_from_string(*policy); parsed.has_value())
            tab_settings.tab_load_policy = *parsed;
    }
    if (auto threshold = settings.as_object().get_integer<u16>(TAB_LOAD_THRESHOLD_KEY); threshold.has_value() && *threshold > 0)
        tab_settings.tab_load_threshold = *threshold;
    if (auto background = settings.as_object().get_bool(OPEN_LINKS_IN_BACKGROUND_KEY); background.has_value())
        tab_settings.open_links_in_background = *background;
    if (auto keep_open = settings.as_object().get_bool(KEEP_WINDOW_OPEN_ON_LAST_TAB_KEY); keep_open.has_value())
        tab_settings.keep_window_open_on_last_tab = *keep_open;
    if (auto confirm = settings.as_object().get_bool(CONFIRM_CLOSE_TABS_KEY); confirm.has_value())
        tab_settings.confirm_close_tabs = *confirm;
    if (auto threshold = settings.as_object().get_integer<u16>(CONFIRM_CLOSE_TAB_THRESHOLD_KEY); threshold.has_value())
        tab_settings.confirm_close_tab_threshold = clamp(*threshold, static_cast<u16>(1), static_cast<u16>(9999));
    if (auto action = settings.as_object().get_string(LEAF_DOUBLE_CLICK_ACTION_KEY); action.has_value()) {
        if (auto parsed = leaf_double_click_action_from_string(*action); parsed.has_value())
            tab_settings.leaf_double_click_action = *parsed;
    }
    if (auto value = settings.as_object().get_bool(REMOVE_TAB_SPACING_MAXIMIZED_KEY); value.has_value()) tab_settings.remove_tab_spacing_maximized = *value;
    if (auto value = settings.as_object().get_bool(ALIGN_NEXT_CLOSE_BUTTON_KEY); value.has_value()) tab_settings.align_next_close_button = *value;
    if (auto value = settings.as_object().get_bool(AUTO_OPEN_STACK_EDITOR_KEY); value.has_value()) tab_settings.auto_open_stack_editor = *value;
    if (auto value = settings.as_object().get_bool(SHOW_TAB_PREVIEW_POPUP_KEY); value.has_value()) tab_settings.show_tab_preview_popup = *value;
    if (auto value = settings.as_object().get_bool(SHOW_TAB_THUMBNAILS_KEY); value.has_value()) tab_settings.show_tab_thumbnails = *value;
    if (auto value = settings.as_object().get_integer<u16>(TAB_THUMBNAIL_HEIGHT_KEY); value.has_value()) tab_settings.tab_thumbnail_height = clamp(*value, static_cast<u16>(24), static_cast<u16>(48));
    if (auto value = settings.as_object().get_bool(SHOW_TAB_MEMORY_USAGE_KEY); value.has_value()) tab_settings.show_tab_memory_usage = *value;
    if (auto value = settings.as_object().get_bool(DIM_HIBERNATED_TABS_KEY); value.has_value()) tab_settings.dim_hibernated_tabs = *value;
    if (auto value = settings.as_object().get_bool(DETECT_PAGE_TITLE_NOTIFICATIONS_KEY); value.has_value()) tab_settings.detect_page_title_notifications = *value;
    if (auto value = settings.as_object().get_bool(SHOW_UNREAD_INDICATORS_KEY); value.has_value()) tab_settings.show_unread_indicators = *value;
    if (auto value = settings.as_object().get_string(UNREAD_INDICATOR_STYLE_KEY); value.has_value()) {
        if (auto parsed = tab_unread_indicator_style_from_string(*value); parsed.has_value()) tab_settings.unread_indicator_style = *parsed;
    }
    if (auto value = settings.as_object().get_integer<u16>(INACTIVE_TAB_DAYS_KEY); value.has_value()) tab_settings.inactive_tab_days = clamp(*value, static_cast<u16>(1), static_cast<u16>(3650));
    if (auto value = settings.as_object().get_string(LOAD_PROGRESS_MODE_KEY); value.has_value()) {
        if (auto parsed = tab_load_progress_mode_from_string(*value); parsed.has_value()) tab_settings.load_progress_mode = *parsed;
    }
    if (auto value = settings.as_object().get_string(CYCLE_ORDER_KEY); value.has_value()) {
        if (auto parsed = tab_cycle_order_from_string(*value); parsed.has_value()) tab_settings.cycle_order = *parsed;
    }
    if (auto value = settings.as_object().get_bool(SHOW_TAB_CYCLER_KEY); value.has_value()) tab_settings.show_tab_cycler = *value;
    if (auto value = settings.as_object().get_string(CYCLER_PRESENTATION_KEY); value.has_value()) {
        if (auto parsed = tab_cycler_presentation_from_string(*value); parsed.has_value()) tab_settings.cycler_presentation = *parsed;
    }
    if (auto value = settings.as_object().get_bool(SWITCH_TABS_BY_SCROLLING_KEY); value.has_value()) tab_settings.switch_tabs_by_scrolling = *value;
    if (auto value = settings.as_object().get_bool(MINIMIZE_ACTIVE_TAB_KEY); value.has_value()) tab_settings.minimize_active_tab = *value;
    if (auto value = settings.as_object().get_bool(TAB_SELECTION_ENABLED_KEY); value.has_value()) tab_settings.tab_selection_enabled = *value;
    if (auto value = settings.as_object().get_bool(INCLUDE_ACTIVE_TAB_IN_INITIAL_SELECTION_KEY); value.has_value()) tab_settings.include_active_tab_in_initial_selection = *value;
    if (auto value = settings.as_object().get_string(AUDIO_POLICY_KEY); value.has_value()) {
        if (auto parsed = tab_audio_policy_from_string(*value); parsed.has_value()) tab_settings.audio_policy = *parsed;
    }
    if (auto value = settings.as_object().get_bool(TILING_ENABLED_KEY); value.has_value()) tab_settings.tiling_enabled = *value;
    if (auto value = settings.as_object().get_bool(SHOW_TITLE_BAR_ON_EACH_TILE_KEY); value.has_value()) tab_settings.show_title_bar_on_each_tile = *value;
    normalize_tab_settings(tab_settings, previous);
    return tab_settings;
}

void Settings::set_tab_settings(TabSettings tab_settings)
{
    normalize_tab_settings(tab_settings, m_tab_settings);

    // A collapsed sidebar leaves the toolbar across the top of the window, so switching to everything in the sidebar
    // opens the sidebar to show the choice. It can be collapsed again afterwards.
    auto everything_in_sidebar = [](TabSettings const& settings) {
        return settings.vertical_tabs_enabled && settings.everything_in_sidebar;
    };
    if (everything_in_sidebar(tab_settings) && !everything_in_sidebar(m_tab_settings))
        tab_settings.vertical_tabs_expanded = true;

    m_tab_settings = tab_settings;
    persist_settings();

    for (auto& observer : m_observers)
        observer.tab_settings_changed();
}

bool Settings::is_hibernation_site_excluded(URL::URL const& url) const
{
    auto site = Web::content_blocking_site(url);
    return site.has_value() && m_tab_settings.hibernation_site_exclusions.contains(site.value());
}

ErrorOr<void> Settings::set_hibernation_site_excluded(URL::URL const& url, bool excluded)
{
    return set_hibernation_site_excluded_impl(url, excluded, {});
}

ErrorOr<void> Settings::set_hibernation_site_excluded_impl(URL::URL const& url, bool excluded, Function<ErrorOr<void>()> before_replace)
{
    auto site = Web::content_blocking_site(url);
    if (!site.has_value() || site->bytes().size() > MAX_HIBERNATION_SITE_BYTES)
        return Error::from_string_literal("Site hibernation preferences require an HTTP or HTTPS URL with a bounded hostname");

    auto settings = m_tab_settings;
    if (excluded) {
        if (!settings.hibernation_site_exclusions.contains(site.value()) && settings.hibernation_site_exclusions.size() >= MAX_HIBERNATION_SITE_EXCLUSIONS)
            return Error::from_string_literal("Too many hibernation site exclusions");
        if (settings.hibernation_site_exclusions.contains(site.value()))
            return {};
        settings.hibernation_site_exclusions.set(site.release_value());
    } else if (settings.hibernation_site_exclusions.contains(site.value())) {
        settings.hibernation_site_exclusions.remove(site.value());
    } else {
        return {};
    }

    // Prepare the replacement JSON without publishing the new in-memory preference first. Unlike
    // the general settings setters, this API reports persistence failure to its UI caller.
    auto serialized_settings = serialize_json();
    auto tabs = serialized_settings.as_object().get_object(TAB_SETTINGS_KEY);
    VERIFY(tabs.has_value());
    JsonObject updated_tabs = tabs.value();
    updated_tabs.set(HIBERNATION_SITE_EXCLUSIONS_KEY, [&] {
        JsonArray values;
        values.ensure_capacity(settings.hibernation_site_exclusions.size());
        for (auto const& saved_site : settings.hibernation_site_exclusions)
            values.must_append(saved_site);
        return values;
    }());
    serialized_settings.as_object().set(TAB_SETTINGS_KEY, move(updated_tabs));
    if (!m_settings_path.is_empty()) {
        TRY(write_settings_json_atomically(m_settings_path, serialized_settings, move(before_replace)));
    } else if (before_replace) {
        // Preserve the pre-replace failure seam for in-memory mirrors as well.
        TRY(before_replace());
    }

    m_tab_settings = move(settings);
    notify_persisted(serialized_settings);
    for (auto& observer : m_observers)
        observer.tab_settings_changed();
    return {};
}

ErrorOr<void> Settings::set_gesture_settings(Web::Interaction::GestureConfiguration gesture_settings)
{
    TRY(Web::Interaction::validate_gesture_configuration(gesture_settings));

    auto serialized_gesture_settings = TRY(Web::Interaction::encode_gesture_configuration(gesture_settings));
    auto gesture_settings_json = TRY(JsonValue::from_string(serialized_gesture_settings));
    auto settings_json = serialize_json();
    settings_json.as_object().set(GESTURE_SETTINGS_KEY, move(gesture_settings_json));

    // The UI keeps a mirror with no settings file. Its on_persist callback sends the candidate to the Hub, which owns
    // and persists the settings. A standalone/file-owning Settings instance writes before publishing the new value so
    // a failed write leaves its previous in-memory state intact.
    if (!m_settings_path.is_empty())
        TRY(write_json_file(m_settings_path, settings_json));

    m_gesture_settings = move(gesture_settings);
    notify_persisted(settings_json);

    for (auto& observer : m_observers)
        observer.gesture_settings_changed();
    return {};
}

ErrorOr<void> Settings::set_mouse_settings(Web::Interaction::MouseConfiguration mouse_settings)
{
    TRY(Web::Interaction::validate_mouse_configuration(mouse_settings));
    auto serialized_mouse_settings = TRY(Web::Interaction::encode_mouse_configuration(mouse_settings));
    auto mouse_settings_json = TRY(JsonValue::from_string(serialized_mouse_settings));
    auto settings_json = serialize_json();
    settings_json.as_object().set(MOUSE_SETTINGS_KEY, move(mouse_settings_json));

    // The file-owning settings instance persists before publishing. The UI mirror has no path and forwards the
    // complete candidate through on_persist to the Hub owner, like gesture settings.
    if (!m_settings_path.is_empty())
        TRY(write_json_file(m_settings_path, settings_json));

    m_mouse_settings = move(mouse_settings);
    notify_persisted(settings_json);
    for (auto& observer : m_observers)
        observer.mouse_settings_changed();
    return {};
}

BrowsingBehavior Settings::parse_browsing_behavior(JsonValue const& settings)
{
    if (!settings.is_object())
        return {};

    BrowsingBehavior browsing_behavior;

    if (auto enable_autoscroll = settings.as_object().get_bool(ENABLE_AUTOSCROLL_KEY); enable_autoscroll.has_value())
        browsing_behavior.enable_autoscroll = *enable_autoscroll;
    if (auto enable_primary_paste = settings.as_object().get_bool(ENABLE_PRIMARY_PASTE_KEY); enable_primary_paste.has_value())
        browsing_behavior.enable_primary_paste = *enable_primary_paste;

    return browsing_behavior;
}

BrowsingBehavior Settings::browsing_behavior() const
{
    auto browsing_behavior = m_browsing_behavior;

    // Override browsing behaviors depending on what the system supports. We do this here, rather than persisting the
    // setting override, so that we don't persist unsupported behavior when headless mode is used.
    browsing_behavior.enable_primary_paste &= Application::the().supports_clipboard_type(Application::ClipboardType::Selection);

    return browsing_behavior;
}

void Settings::set_browsing_behavior(BrowsingBehavior browsing_behavior)
{
    m_browsing_behavior = browsing_behavior;
    persist_settings();

    for (auto& observer : m_observers)
        observer.browsing_behavior_changed();
}

void Settings::set_search_engine_settings(SearchEngineSettings search_engine_settings)
{
    bool default_engine_changed = m_search_engine_settings.engine.has_value() != search_engine_settings.engine.has_value()
        || (m_search_engine_settings.engine.has_value() && search_engine_settings.engine.has_value()
            && m_search_engine_settings.engine->id != search_engine_settings.engine->id);

    if (search_engine_settings.engine.has_value()) {
        auto selected = find_enabled_search_engine_by_id(search_engine_settings.engine->id);
        if (selected.has_value())
            search_engine_settings.engine = selected.release_value();
        else
            search_engine_settings.engine = first_enabled_builtin_search_engine();
    }
    auto sanitize_id = [&](Optional<String>& id) {
        if (id.has_value() && !find_enabled_search_engine_by_id(*id).has_value())
            id.clear();
    };
    sanitize_id(search_engine_settings.private_engine_id);
    sanitize_id(search_engine_settings.last_selected_engine_id);
    if (search_engine_settings.image_engine_id.has_value()) {
        auto image = find_enabled_search_engine_by_id(*search_engine_settings.image_engine_id);
        if (!image.has_value() || !image->image_search.has_value())
            search_engine_settings.image_engine_id.clear();
    }
    if (default_engine_changed || !search_engine_settings.keep_last_selected_engine)
        search_engine_settings.last_selected_engine_id.clear();

    m_search_engine_settings = move(search_engine_settings);
    persist_settings();
    for (auto& observer : m_observers)
        observer.search_engine_settings_changed();
}

Optional<SearchEngine> Settings::parse_custom_search_engine(JsonValue const& value)
{
    if (!value.is_object())
        return {};

    auto name = value.as_object().get_string(SEARCH_ENGINE_NAME_KEY);
    auto url = value.as_object().get_string(SEARCH_ENGINE_URL_KEY);
    if (!name.has_value() || name->is_empty() || !url.has_value())
        return {};

    auto parsed_url = URL::Parser::basic_parse(*url);
    if (!parsed_url.has_value() || !parsed_url->scheme().is_one_of("http"sv, "https"sv) || !parsed_url->username().is_empty() || !parsed_url->password().is_empty())
        return {};

    if (auto nickname = value.as_object().get(SEARCH_ENGINE_NICKNAME_KEY); nickname.has_value() && !nickname->is_string())
        return {};

    SearchEngine engine {
        .name = name.release_value(),
        .query_url = url.release_value(),
        .id = value.as_object().get_string(SEARCH_ENGINE_ID_KEY).value_or(MUST(String::formatted("custom:{}", generate_random_uuid()))),
        .nickname = value.as_object().get_string(SEARCH_ENGINE_NICKNAME_KEY).value_or(String {}),
        .order = value.as_object().get_u32(SEARCH_ENGINE_ORDER_KEY).value_or(0),
        .enabled = value.as_object().get_bool(SEARCH_ENGINE_ENABLED_KEY).value_or(true),
    };
    if (engine.id.is_empty())
        engine.id = MUST(String::formatted("custom:{}", generate_random_uuid()));
    if (auto method = value.as_object().get_string(SEARCH_ENGINE_METHOD_KEY); method.has_value()) {
        if (*method == "post-form"sv)
            engine.query_method = SearchRequestMethod::PostForm;
        else if (*method != "get"sv)
            return {};
    }
    auto parse_parameters = [](JsonValue const& list, Vector<SearchParameter>& output) {
        if (!list.is_array() || list.as_array().size() > 64)
            return false;
        auto const& items = list.as_array();
        for (size_t index = 0; index < items.size(); ++index) {
            auto const& item = items.at(index);
            if (!item.is_object())
                return false;
            auto parameter_name = item.as_object().get_string("name"sv);
            auto field_value = item.as_object().get_string("value"sv);
            if (!parameter_name.has_value() || parameter_name->is_empty() || parameter_name->bytes().size() > 4096 || !field_value.has_value() || field_value->bytes().size() > 4096)
                return false;
            output.append(SearchParameter { .name = *parameter_name, .value_template = *field_value });
        }
        return true;
    };
    if (auto parameters = value.as_object().get(SEARCH_ENGINE_PARAMETERS_KEY); parameters.has_value() && !parse_parameters(*parameters, engine.query_parameters))
        return {};
    if (engine.query_method == SearchRequestMethod::Get && !engine.query_url.contains("%s"sv) && !engine.query_url.contains("%S"sv))
        return {};
    if (engine.query_method == SearchRequestMethod::PostForm
        && (engine.query_parameters.is_empty() || !any_of(engine.query_parameters, [](auto const& parameter) { return parameter.value_template.contains("{{searchTerms}}"sv); })))
        return {};

    if (auto image_value = value.as_object().get_object(SEARCH_ENGINE_IMAGE_KEY); image_value.has_value()) {
        auto image_url = image_value->get_string("url"sv);
        auto image_method = image_value->get_string("method"sv);
        if (!image_url.has_value())
            return {};
        auto parsed_image_url = URL::Parser::basic_parse(*image_url);
        if (!parsed_image_url.has_value() || !parsed_image_url->scheme().is_one_of("http"sv, "https"sv) || !parsed_image_url->username().is_empty() || !parsed_image_url->password().is_empty())
            return {};
        ImageSearchTemplate image_template { .action_url = *image_url };
        if (image_method.has_value() && *image_method == "post-form"sv)
            image_template.method = SearchRequestMethod::PostForm;
        else if (image_method.has_value() && *image_method != "get"sv)
            return {};
        if (auto parameters = image_value->get("parameters"sv); parameters.has_value() && !parse_parameters(*parameters, image_template.parameters))
            return {};
        if (image_template.method == SearchRequestMethod::Get && !image_template.action_url.contains("{{imageUrl}}"sv) && !image_template.action_url.contains("{{imageDataBase64}}"sv))
            return {};
        if (image_template.method == SearchRequestMethod::PostForm
            && (image_template.parameters.is_empty() || !any_of(image_template.parameters, [](auto const& parameter) { return parameter.value_template.contains("{{imageUrl}}"sv) || parameter.value_template.contains("{{imageDataBase64}}"sv); })))
            return {};
        engine.image_search = move(image_template);
    }
    if (auto suggestions_url = value.as_object().get_string(SEARCH_SUGGESTIONS_URL_KEY); suggestions_url.has_value() && !suggestions_url->is_empty()) {
        auto parsed_suggestions_url = URL::Parser::basic_parse(*suggestions_url);
        if (!parsed_suggestions_url.has_value() || !parsed_suggestions_url->scheme().is_one_of("http"sv, "https"sv)
            || !parsed_suggestions_url->username().is_empty() || !parsed_suggestions_url->password().is_empty()
            || !suggestions_url->contains("%s"sv))
            return {};
        auto format = SearchSuggestionsFormat::OpenSearch;
        if (auto saved_format = value.as_object().get_string(SEARCH_ENGINE_SUGGESTIONS_FORMAT_KEY); saved_format.has_value()) {
            if (*saved_format == "duckduckgo"sv)
                format = SearchSuggestionsFormat::DuckDuckGo;
            else if (*saved_format == "yahoo"sv)
                format = SearchSuggestionsFormat::Yahoo;
            else if (*saved_format != "open-search"sv)
                return {};
        }
        engine.suggestions = SearchSuggestions { *suggestions_url, format };
        engine.suggestions_url = suggestions_url.release_value();
    }
    return engine;
}

ErrorOr<void> Settings::update_builtin_search_engine(SearchEngine engine)
{
    auto builtin = find_builtin_search_engine_by_id(engine.id);
    if (!builtin.has_value())
        return Error::from_string_literal("The built-in search engine no longer exists");
    engine.order = builtin->order;
    auto serialized = serialize_search_engine_record(engine, true);
    auto parsed = parse_custom_search_engine(JsonValue { move(serialized) });
    if (!parsed.has_value())
        return Error::from_string_literal("Invalid search engine settings");
    engine = parsed.release_value();
    engine.order = builtin->order;

    auto other_builtins = effective_builtin_search_engines();
    if (search_engine_name_is_in_use(engine.name, other_builtins, m_custom_search_engines, Optional<StringView> { StringView { engine.id } }))
        return Error::from_string_literal("A search engine with this name already exists");
    if (engine.nickname.is_empty() || !is_valid_search_engine_nickname(engine.nickname))
        return Error::from_string_literal("Search engine nickname must contain 1 to 32 ASCII letters, numbers, dots, underscores, or hyphens");
    engine.nickname = engine.nickname.to_ascii_lowercase();
    if (search_engine_nickname_is_in_use(engine.nickname, other_builtins, m_custom_search_engines, m_search_engine_settings, Optional<StringView> { StringView { engine.id } }))
        return Error::from_string_literal("A search engine with this nickname already exists");

    auto override = find_value(m_builtin_search_engine_overrides, [&](auto const& current) { return current.id == engine.id; });
    if (override.has_value())
        *override = engine;
    else
        m_builtin_search_engine_overrides.append(engine);

    if (m_search_engine_settings.engine.has_value() && m_search_engine_settings.engine->id == engine.id) {
        if (engine.enabled)
            m_search_engine_settings.engine = engine;
        else
            m_search_engine_settings.engine = first_enabled_builtin_search_engine();
    }
    if (m_search_engine_settings.private_engine_id == engine.id && !engine.enabled)
        m_search_engine_settings.private_engine_id.clear();
    if (m_search_engine_settings.last_selected_engine_id == engine.id && !engine.enabled)
        m_search_engine_settings.last_selected_engine_id.clear();
    if (m_search_engine_settings.image_engine_id == engine.id && (!engine.enabled || !engine.image_search.has_value()))
        m_search_engine_settings.image_engine_id.clear();

    persist_settings();
    for (auto& observer : m_observers)
        observer.search_engine_settings_changed();
    return {};
}

ErrorOr<void> Settings::set_builtin_search_engine_enabled(StringView id, bool enabled)
{
    auto engine = find_search_engine_by_id(id);
    if (!engine.has_value() || !find_builtin_search_engine_by_id(id).has_value())
        return Error::from_string_literal("The built-in search engine no longer exists");
    engine->enabled = enabled;
    return update_builtin_search_engine(engine.release_value());
}

ErrorOr<void> Settings::add_custom_search_engine(SearchEngine search_engine)
{
    if (search_engine.id.starts_with_bytes("builtin:"sv))
        return Error::from_string_literal("Custom search engine IDs must not use the built-in namespace");
    if (search_engine_name_is_in_use(search_engine.name, effective_builtin_search_engines(), m_custom_search_engines))
        return Error::from_string_literal("A search engine with this name already exists");
    if (search_engine.id.is_empty())
        search_engine.id = MUST(String::formatted("custom:{}", generate_random_uuid()));
    if (find_search_engine_by_id(search_engine.id).has_value())
        return Error::from_string_literal("A search engine with this ID already exists");
    if (search_engine.nickname.is_empty())
        search_engine.nickname = unique_search_engine_nickname(search_engine.name, effective_builtin_search_engines(), m_custom_search_engines, m_search_engine_settings);
    else if (!is_valid_search_engine_nickname(search_engine.nickname))
        return Error::from_string_literal("Search engine nickname must contain 1 to 32 ASCII letters, numbers, dots, underscores, or hyphens");
    search_engine.nickname = search_engine.nickname.to_ascii_lowercase();
    if (search_engine_nickname_is_in_use(search_engine.nickname, effective_builtin_search_engines(), m_custom_search_engines, m_search_engine_settings))
        return Error::from_string_literal("A search engine with this nickname already exists");
    search_engine.order = static_cast<u32>(m_custom_search_engines.size());

    m_custom_search_engines.append(move(search_engine));
    persist_settings();

    for (auto& observer : m_observers)
        observer.search_engine_settings_changed();
    return {};
}

ErrorOr<void> Settings::update_custom_search_engine(SearchEngine search_engine)
{
    if (search_engine.id.starts_with_bytes("builtin:"sv))
        return Error::from_string_literal("The custom search engine no longer exists");
    for (auto& existing : m_custom_search_engines) {
        if (existing.id != search_engine.id)
            continue;
        if (search_engine_name_is_in_use(search_engine.name, effective_builtin_search_engines(), m_custom_search_engines, Optional<StringView> { StringView { existing.id } }))
            return Error::from_string_literal("A search engine with this name already exists");
        if (search_engine.nickname.is_empty())
            search_engine.nickname = unique_search_engine_nickname(search_engine.name, effective_builtin_search_engines(), m_custom_search_engines, m_search_engine_settings, Optional<StringView> { StringView { existing.id } });
        else if (!is_valid_search_engine_nickname(search_engine.nickname))
            return Error::from_string_literal("Search engine nickname must contain 1 to 32 ASCII letters, numbers, dots, underscores, or hyphens");
        search_engine.nickname = search_engine.nickname.to_ascii_lowercase();
        if (search_engine_nickname_is_in_use(search_engine.nickname, effective_builtin_search_engines(), m_custom_search_engines, m_search_engine_settings, Optional<StringView> { StringView { existing.id } }))
            return Error::from_string_literal("A search engine with this nickname already exists");
        search_engine.order = existing.order;
        existing = move(search_engine);
        if (m_search_engine_settings.engine.has_value() && m_search_engine_settings.engine->id == existing.id) {
            if (existing.enabled)
                m_search_engine_settings.engine = existing;
            else
                m_search_engine_settings.engine = first_enabled_builtin_search_engine();
        }
        if (m_search_engine_settings.private_engine_id == existing.id && !existing.enabled)
            m_search_engine_settings.private_engine_id.clear();
        if (m_search_engine_settings.last_selected_engine_id == existing.id && !existing.enabled)
            m_search_engine_settings.last_selected_engine_id.clear();
        if (m_search_engine_settings.image_engine_id == existing.id && (!existing.enabled || !existing.image_search.has_value()))
            m_search_engine_settings.image_engine_id.clear();
        persist_settings();
        for (auto& observer : m_observers)
            observer.search_engine_settings_changed();
        return {};
    }
    return Error::from_string_literal("The custom search engine no longer exists");
}

ErrorOr<void> Settings::remove_builtin_search_engine(StringView id)
{
    if (!find_builtin_search_engine_by_id(id).has_value())
        return Error::from_string_literal("The built-in search engine no longer exists");
    if (m_removed_builtin_search_engine_ids.contains(id))
        return {};
    auto owned_id = TRY(String::from_utf8(id));
    m_removed_builtin_search_engine_ids.set(owned_id);
    if (m_search_engine_settings.engine.has_value() && m_search_engine_settings.engine->id == id)
        m_search_engine_settings.engine = first_enabled_builtin_search_engine();
    if (m_search_engine_settings.private_engine_id == id)
        m_search_engine_settings.private_engine_id.clear();
    if (m_search_engine_settings.image_engine_id == id)
        m_search_engine_settings.image_engine_id.clear();
    if (m_search_engine_settings.last_selected_engine_id == id)
        m_search_engine_settings.last_selected_engine_id.clear();
    persist_settings();
    for (auto& observer : m_observers)
        observer.search_engine_settings_changed();
    return {};
}

ErrorOr<void> Settings::move_custom_search_engine(StringView id, i32 offset)
{
    if (offset != -1 && offset != 1)
        return Error::from_string_literal("Search engine movement must be one position");
    size_t index = m_custom_search_engines.size();
    for (size_t i = 0; i < m_custom_search_engines.size(); ++i) {
        if (m_custom_search_engines[i].id == id) {
            index = i;
            break;
        }
    }
    if (index == m_custom_search_engines.size())
        return Error::from_string_literal("The custom search engine no longer exists");
    auto target = static_cast<ssize_t>(index) + offset;
    if (target < 0 || target >= static_cast<ssize_t>(m_custom_search_engines.size()))
        return Error::from_string_literal("The search engine is already at that end of the list");
    AK::swap(m_custom_search_engines[index], m_custom_search_engines[static_cast<size_t>(target)]);
    for (size_t i = 0; i < m_custom_search_engines.size(); ++i)
        m_custom_search_engines[i].order = static_cast<u32>(i);
    persist_settings();
    for (auto& observer : m_observers)
        observer.search_engine_settings_changed();
    return {};
}

ErrorOr<void> Settings::remove_custom_search_engine(StringView id)
{
    auto existing = find_value(m_custom_search_engines, [&](auto const& engine) { return engine.id == id; });
    if (!existing.has_value())
        return Error::from_string_literal("The custom search engine no longer exists");
    if (m_search_engine_settings.engine.has_value() && m_search_engine_settings.engine->id == id)
        m_search_engine_settings.engine.clear();
    if (m_search_engine_settings.private_engine_id == id)
        m_search_engine_settings.private_engine_id.clear();
    if (m_search_engine_settings.image_engine_id == id)
        m_search_engine_settings.image_engine_id.clear();
    if (m_search_engine_settings.last_selected_engine_id == id)
        m_search_engine_settings.last_selected_engine_id.clear();

    m_custom_search_engines.remove_all_matching([&](auto const& engine) { return engine.id == id; });
    for (size_t i = 0; i < m_custom_search_engines.size(); ++i)
        m_custom_search_engines[i].order = static_cast<u32>(i);

    persist_settings();
    for (auto& observer : m_observers)
        observer.search_engine_settings_changed();
    return {};
}

ErrorOr<ByteString> Settings::reset_search_engines_with_profile_backup()
{
    if (m_settings_path.is_empty())
        return Error::from_string_literal("The profile settings file is unavailable; search engines were not reset");

    auto settings = serialize_json();
    auto search_engine_settings = settings.as_object().get("searchEngine"sv);
    if (!search_engine_settings.has_value())
        return Error::from_string_literal("Search engine settings could not be backed up; nothing was reset");

    JsonObject backup;
    backup.set("version"sv, 1);
    backup.set("searchEngine"sv, search_engine_settings.release_value());
    auto backup_path = ByteString::formatted("{}.search-engines-backup-{}.json", m_settings_path, generate_random_uuid());
    TRY(write_json_file(backup_path, JsonValue { move(backup) }));

    reset_search_engines();
    return backup_path;
}

void Settings::reset_search_engines()
{
    m_custom_search_engines.clear();
    m_builtin_search_engine_overrides.clear();
    m_removed_builtin_search_engine_ids.clear();
    m_search_engine_settings.engine = find_enabled_search_engine_by_id("builtin:google"sv);
    m_search_engine_settings.private_engine_id.clear();
    m_search_engine_settings.image_engine_id.clear();
    m_search_engine_settings.last_selected_engine_id.clear();
    persist_settings();
    for (auto& observer : m_observers)
        observer.search_engine_settings_changed();
}

Vector<SearchEngine> Settings::effective_builtin_search_engines() const
{
    Vector<SearchEngine> engines;
    engines.ensure_capacity(builtin_search_engines().size());
    for (auto const& builtin : builtin_search_engines()) {
        if (m_removed_builtin_search_engine_ids.contains(builtin.id))
            continue;
        auto override = find_value(m_builtin_search_engine_overrides, [&](auto const& candidate) { return candidate.id == builtin.id; });
        engines.append(override.has_value() ? *override : builtin);
    }
    return engines;
}

Optional<SearchEngine> Settings::first_enabled_builtin_search_engine() const
{
    auto engines = effective_builtin_search_engines();
    if (auto google = find_value(engines, [&](auto const& engine) { return engine.id == "builtin:google"sv && engine.enabled; }); google.has_value())
        return *google;
    if (auto first = find_value(engines, [](auto const& engine) { return engine.enabled; }); first.has_value())
        return *first;
    if (auto first_custom = find_value(m_custom_search_engines, [](auto const& engine) { return engine.enabled; }); first_custom.has_value())
        return *first_custom;
    return {};
}

Vector<SearchEngine> Settings::available_search_engines() const
{
    auto engines = effective_builtin_search_engines();
    for (auto const& custom : m_custom_search_engines)
        engines.append(custom);
    return engines;
}

Optional<SearchEngine> Settings::find_search_engine_by_name(StringView name) const
{
    auto engines = available_search_engines();
    if (auto result = find_value(engines, [&](auto const& engine) { return engine.name.equals_ignoring_ascii_case(name); }); result.has_value())
        return *result;
    return {};
}

Optional<SearchEngine> Settings::find_search_engine_by_id(StringView id) const
{
    auto builtin_engines = effective_builtin_search_engines();
    if (auto result = find_value(builtin_engines, [&](auto const& engine) { return engine.id == id; }); result.has_value())
        return *result;
    if (auto result = find_value(m_custom_search_engines, [&](auto const& engine) { return engine.id == id; }); result.has_value())
        return *result;
    return {};
}

Optional<SearchEngine> Settings::find_enabled_search_engine_by_id(StringView id) const
{
    auto engine = find_search_engine_by_id(id);
    if (!engine.has_value() || !engine->enabled)
        return {};
    return engine;
}

Optional<SearchEngine> Settings::search_engine_for(IsPrivate is_private) const
{
    if (is_private == IsPrivate::Yes && m_search_engine_settings.private_engine_id.has_value()) {
        if (auto private_engine = find_enabled_search_engine_by_id(*m_search_engine_settings.private_engine_id); private_engine.has_value())
            return private_engine;
    }
    if (m_search_engine_settings.keep_last_selected_engine && m_search_engine_settings.last_selected_engine_id.has_value()) {
        if (auto last_selected = find_enabled_search_engine_by_id(*m_search_engine_settings.last_selected_engine_id); last_selected.has_value())
            return last_selected;
    }
    if (m_search_engine_settings.engine.has_value()) {
        if (auto selected = find_enabled_search_engine_by_id(m_search_engine_settings.engine->id); selected.has_value())
            return selected;
        return {};
    }
    return {};
}

Optional<ResolvedSearchQuery> Settings::resolve_search_query(IsPrivate is_private, StringView query) const
{
    if (!query.is_empty() && query[0] == '@') {
        auto separator = query.find(' ');
        if (separator.has_value() && *separator > 1) {
            auto nickname = query.substring_view(1, *separator - 1);
            auto all_engines = available_search_engines();
            auto search_engine = find_value(all_engines, [&](auto const& candidate) { return candidate.nickname.equals_ignoring_ascii_case(nickname); });
            if (search_engine.has_value()) {
                if (!search_engine->enabled)
                    return {};
                return ResolvedSearchQuery { *search_engine, MUST(String::from_utf8(query.substring_view(*separator + 1))), true };
            }
        }
    }

    auto engine = search_engine_for(is_private);
    if (!engine.has_value())
        return {};
    return ResolvedSearchQuery { engine.release_value(), MUST(String::from_utf8(query)), false };
}

Optional<ResolvedLocalSearchQuery> Settings::resolve_local_search_query(StringView query) const
{
    if (query.is_empty() || query[0] != '@')
        return {};
    auto separator = query.find(' ');
    if (!separator.has_value() || *separator <= 1)
        return {};
    auto nickname = query.substring_view(1, *separator - 1);
    auto local_query = MUST(String::from_utf8(query.substring_view(*separator + 1)));
    auto matches = [&](LocalSearchShortcutSettings const& settings, StringView default_nickname) {
        auto effective_nickname = settings.nickname.is_empty() ? default_nickname : settings.nickname.bytes_as_string_view();
        return settings.enabled && effective_nickname.equals_ignoring_ascii_case(nickname);
    };
    auto conflicts_with_engine = [&](StringView candidate) {
        auto collides = [&](SearchEngine const& engine) {
            return engine.nickname.equals_ignoring_ascii_case(candidate) || engine.name.equals_ignoring_ascii_case(candidate);
        };
        auto builtin_engines = effective_builtin_search_engines();
        return any_of(builtin_engines, collides) || any_of(m_custom_search_engines, collides);
    };
    if (matches(m_search_engine_settings.bookmarks_shortcut, "bookmarks"sv)
        && !conflicts_with_engine(m_search_engine_settings.bookmarks_shortcut.nickname.is_empty() ? "bookmarks"sv : m_search_engine_settings.bookmarks_shortcut.nickname.bytes_as_string_view()))
        return ResolvedLocalSearchQuery { LocalSearchScope::Bookmarks, move(local_query) };
    if (matches(m_search_engine_settings.history_shortcut, "history"sv)
        && !conflicts_with_engine(m_search_engine_settings.history_shortcut.nickname.is_empty() ? "history"sv : m_search_engine_settings.history_shortcut.nickname.bytes_as_string_view()))
        return ResolvedLocalSearchQuery { LocalSearchScope::History, move(local_query) };
    if (matches(m_search_engine_settings.tabs_shortcut, "tabs"sv)
        && !conflicts_with_engine(m_search_engine_settings.tabs_shortcut.nickname.is_empty() ? "tabs"sv : m_search_engine_settings.tabs_shortcut.nickname.bytes_as_string_view()))
        return ResolvedLocalSearchQuery { LocalSearchScope::Tabs, move(local_query) };
    return {};
}

void Settings::remember_search_engine_use(SearchEngine const& engine)
{
    if (!m_search_engine_settings.keep_last_selected_engine
        || (m_search_engine_settings.last_selected_engine_id.has_value() && *m_search_engine_settings.last_selected_engine_id == engine.id))
        return;
    m_search_engine_settings.last_selected_engine_id = engine.id;
    persist_settings();
    for (auto& observer : m_observers)
        observer.search_engine_settings_changed();
}

Optional<SearchEngine> Settings::image_search_engine() const
{
    if (!m_search_engine_settings.image_engine_id.has_value())
        return {};
    auto engine = find_enabled_search_engine_by_id(*m_search_engine_settings.image_engine_id);
    if (!engine.has_value() || !engine->image_search.has_value())
        return {};
    return engine;
}

void Settings::set_autoplay_policy(Web::HTML::AutoplayPolicy policy)
{
    m_autoplay.policy = policy;
    persist_settings();

    for (auto& observer : m_observers)
        observer.autoplay_settings_changed();
}

void Settings::add_autoplay_site_filter(String const& site_filter, Web::HTML::AutoplayPolicy policy)
{
    auto trimmed_site_filter = MUST(site_filter.trim_whitespace());
    if (trimmed_site_filter.is_empty())
        return;

    m_autoplay.site_filters.set(move(trimmed_site_filter), policy);
    persist_settings();

    for (auto& observer : m_observers)
        observer.autoplay_settings_changed();
}

void Settings::remove_autoplay_site_filter(String const& site_filter)
{
    m_autoplay.site_filters.remove(site_filter);
    persist_settings();

    for (auto& observer : m_observers)
        observer.autoplay_settings_changed();
}

void Settings::remove_all_autoplay_site_filters()
{
    m_autoplay.site_filters.clear();
    persist_settings();

    for (auto& observer : m_observers)
        observer.autoplay_settings_changed();
}

PermissionPolicy Settings::permission_policy(Web::Permissions::PermissionName name) const
{
    return m_permission_policies.get(name).value_or(PermissionPolicy::Ask);
}

void Settings::set_permission_policy(Web::Permissions::PermissionName name, PermissionPolicy policy)
{
    if (permission_policy(name) == policy)
        return;

    m_permission_policies.set(name, policy);
    persist_settings();

    for (auto& observer : m_observers)
        observer.permission_settings_changed(name);
}

HTTP::DiskCacheSettings Settings::disk_cache_settings() const
{
    return { .maximum_size = config_variable_as_integer<u64>(ConfigVariableID::MaximumDiskCacheSize) * MiB };
}

void Settings::set_global_privacy_control(GlobalPrivacyControl global_privacy_control)
{
    m_global_privacy_control = global_privacy_control;
    persist_settings();

    for (auto& observer : m_observers)
        observer.global_privacy_control_changed();
}

void Settings::set_crash_report_sending(CrashReportSending crash_report_sending)
{
    m_crash_report_sending = crash_report_sending;
    persist_settings();

    for (auto& observer : m_observers)
        observer.crash_report_sending_changed();
}

DNSSettings Settings::parse_dns_settings(JsonValue const& dns_settings)
{
    if (!dns_settings.is_object())
        return SystemDNS {};

    auto const& dns_settings_object = dns_settings.as_object();

    if (auto mode = dns_settings_object.get_string("mode"sv); mode.has_value()) {
        if (*mode == "system"sv)
            return SystemDNS {};

        if (*mode == "custom"sv) {
            auto server = dns_settings_object.get_string("server"sv);
            auto port = dns_settings_object.get_u16("port"sv);
            auto type = dns_settings_object.get_string("type"sv);
            auto validate_dnssec_locally = dns_settings_object.get_bool("dnssec"sv);

            if (server.has_value() && port.has_value() && type.has_value()) {
                if (*type == "tls"sv)
                    return DNSOverTLS { .server_address = server->to_byte_string(), .port = *port, .validate_dnssec_locally = validate_dnssec_locally.value_or(false) };
                if (*type == "udp"sv)
                    return DNSOverUDP { .server_address = server->to_byte_string(), .port = *port, .validate_dnssec_locally = validate_dnssec_locally.value_or(false) };
                // RFC 8484, 4.1. The HTTP Request: the server takes queries at the path of its URI.
                if (auto path = dns_settings_object.get_string("path"sv); *type == "https"sv && path.has_value() && path->starts_with('/'))
                    return DNSOverHTTPS { .server_address = server->to_byte_string(), .port = *port, .path = path->to_byte_string(), .validate_dnssec_locally = validate_dnssec_locally.value_or(false) };
            }
        }
    }

    dbgln("Invalid DNS settings in parse_dns_settings, falling back to system DNS");
    return SystemDNS {};
}

void Settings::set_background_networking_enabled(bool enabled)
{
    if (m_background_networking_enabled == enabled)
        return;

    m_background_networking_enabled = enabled;
    persist_settings();

    for (auto& observer : m_observers)
        observer.background_networking_settings_changed();
}

void Settings::set_filter_list_updates_enabled(bool enabled)
{
    if (m_filter_list_updates_enabled == enabled)
        return;

    m_filter_list_updates_enabled = enabled;
    persist_settings();

    for (auto& observer : m_observers)
        observer.background_networking_settings_changed();
}

#if defined(LADYBIRD_HAS_UPDATE_CHECK)
void Settings::set_update_checks_enabled(bool enabled)
{
    if (m_update_checks_enabled == enabled)
        return;

    m_update_checks_enabled = enabled;
    persist_settings();

    for (auto& observer : m_observers)
        observer.background_networking_settings_changed();
}
#endif

Optional<ContentBlockerList const&> Settings::content_blocker_list(StringView identifier) const
{
    for (auto const& list : m_content_blocker_lists) {
        if (list.identifier == identifier)
            return list;
    }
    return {};
}

bool Settings::customization_site_enabled_for_host(CustomizationSiteKind kind, StringView canonical_host) const
{
    auto const& disabled_hosts = customization_site_disabled_hosts(kind);
    auto host = Web::canonical_content_blocking_host(canonical_host);
    // If there are active site gates, an unresolvable destination is not allowed to bypass them.
    return host.has_value() ? !disabled_hosts.contains(*host) : disabled_hosts.is_empty();
}

bool Settings::customization_site_has_disabled_hosts(CustomizationSiteKind kind) const
{
    return !customization_site_disabled_hosts(kind).is_empty();
}

HashTable<String> const& Settings::customization_site_disabled_hosts(CustomizationSiteKind kind) const
{
    switch (kind) {
    case CustomizationSiteKind::Userscripts:
        return m_customization_site_settings.disabled_script_sites;
    case CustomizationSiteKind::UserStyles:
        return m_customization_site_settings.disabled_style_sites;
    }
    VERIFY_NOT_REACHED();
}

ErrorOr<void> Settings::set_customization_site_enabled_for_site(IsPrivate is_private, CustomizationSiteKind kind, URL::URL const& url, bool enabled)
{
    if (is_private == IsPrivate::Yes)
        return Error::from_string_literal("Site customization gates cannot be changed from a private window");
    auto canonical_host = Web::content_blocking_site(url);
    if (!canonical_host.has_value() || canonical_host->bytes().size() > maximum_customization_site_host_bytes)
        return Error::from_string_literal("Site customization controls require an HTTP or HTTPS site with a bounded hostname");

    auto updated = m_customization_site_settings;
    auto& disabled_hosts = kind == CustomizationSiteKind::Userscripts ? updated.disabled_script_sites : updated.disabled_style_sites;
    bool changed = false;
    if (enabled) {
        changed = disabled_hosts.remove(canonical_host.value());
    } else if (!disabled_hosts.contains(canonical_host.value())) {
        if (disabled_hosts.size() >= maximum_customization_site_gates)
            return Error::from_string_literal("Too many site customization gates");
        changed = disabled_hosts.set(canonical_host.release_value()) == HashSetResult::InsertedNewEntry;
    }
    if (!changed)
        return {};

    auto serialized_settings = serialize_json();
    JsonObject customization_sites;
    if (auto existing = serialized_settings.as_object().get_object(CUSTOMIZATION_SITES_KEY); existing.has_value())
        customization_sites = existing.release_value();
    auto write_hosts = [&](StringView key, HashTable<String> const& hosts) {
        JsonArray values;
        values.ensure_capacity(hosts.size());
        for (auto const& host : hosts)
            values.must_append(host);
        customization_sites.set(key, move(values));
    };
    write_hosts(CUSTOMIZATION_DISABLED_SCRIPT_SITES_KEY, updated.disabled_script_sites);
    write_hosts(CUSTOMIZATION_DISABLED_STYLE_SITES_KEY, updated.disabled_style_sites);
    serialized_settings.as_object().set(CUSTOMIZATION_SITES_KEY, move(customization_sites));
    if (!m_settings_path.is_empty())
        TRY(write_settings_json_atomically(m_settings_path, serialized_settings, {}));

    m_customization_site_settings = move(updated);
    notify_persisted(serialized_settings);
    for (auto& observer : m_observers)
        observer.customization_site_settings_changed();
    return {};
}

bool Settings::content_blocker_enabled_for_site(StringView site) const
{
    auto host = Web::canonical_content_blocking_host(site);
    return !host.has_value() || !m_content_blocker_disabled_sites.contains(*host);
}

ErrorOr<void> Settings::set_content_blocker_enabled_for_site(StringView site, bool enabled)
{
    auto host = Web::canonical_content_blocking_host(site);
    if (!host.has_value())
        return Error::from_string_literal("Invalid site hostname");

    auto changed = enabled
        ? m_content_blocker_disabled_sites.remove(*host)
        : m_content_blocker_disabled_sites.set(*host) == HashSetResult::InsertedNewEntry;
    if (!changed)
        return {};

    // FIXME: persist_settings should return an error so we can propagate to the UI.
    persist_settings();

    for (auto& observer : m_observers)
        observer.content_blocker_settings_changed();
    return {};
}

void Settings::set_content_blocker_enabled(bool enabled)
{
    if (m_content_blocker_enabled == enabled)
        return;
    m_content_blocker_enabled = enabled;
    persist_settings();
    for (auto& observer : m_observers)
        observer.content_blocker_settings_changed();
}

ErrorOr<void> Settings::set_content_blocker_preferences(JsonObject const& updates)
{
    auto updated_preferences = m_content_blocker_preferences;
    for (auto const& [key, field] : content_blocker_preference_fields) {
        auto value = updates.get(key);
        if (!value.has_value())
            continue;
        if (!value->is_bool())
            return Error::from_string_literal("Content blocking preferences must be boolean");
        updated_preferences.*field = value->as_bool();
    }
    if (updated_preferences == m_content_blocker_preferences)
        return {};

    auto serialized_settings = serialize_json();
    auto content_blockers = serialized_settings.as_object().get_object(CONTENT_BLOCKERS_KEY);
    VERIFY(content_blockers.has_value());
    for (auto const& [key, field] : content_blocker_preference_fields)
        content_blockers->set(key, updated_preferences.*field);
    serialized_settings.as_object().set(CONTENT_BLOCKERS_KEY, content_blockers.release_value());
    if (!m_settings_path.is_empty())
        TRY(write_settings_json_atomically(m_settings_path, serialized_settings, {}));

    m_content_blocker_preferences = updated_preferences;
    notify_persisted(serialized_settings);
    for (auto& observer : m_observers)
        observer.content_blocker_settings_changed();
    return {};
}

u8 Settings::content_blocker_request_protections() const
{
    using Web::ContentBlocking::RequestProtection;
    u8 protections = 0;
    if (m_content_blocker_preferences.block_remote_fonts)
        protections |= to_underlying(RequestProtection::BlockRemoteFonts);
    if (m_content_blocker_preferences.block_csp_reports)
        protections |= to_underlying(RequestProtection::BlockCspReports);
    if (m_content_blocker_preferences.disable_prefetching)
        protections |= to_underlying(RequestProtection::DisablePrefetching);
    if (m_content_blocker_preferences.block_scripting)
        protections |= to_underlying(RequestProtection::BlockScripting);
    if (!m_content_blocker_preferences.use_cosmetic_filters)
        protections |= to_underlying(RequestProtection::DisableCosmetics);
    if (m_content_blocker_preferences.ignore_generic_cosmetic_filters)
        protections |= to_underlying(RequestProtection::IgnoreGenericCosmetics);
    return protections;
}

bool Settings::content_blocker_social_embed_tag_enabled(ContentBlockerSocialEmbedTag tag) const
{
    return (m_content_blocker_social_embed_tag_mask & static_cast<u8>(tag)) != 0;
}

void Settings::set_content_blocker_social_embed_tag_enabled(ContentBlockerSocialEmbedTag tag, bool enabled)
{
    auto bit = static_cast<u8>(tag);
    VERIFY(bit != 0 && !(bit & (bit - 1)) && !(bit & ~all_content_blocker_social_embed_tags_mask));
    auto new_mask = enabled ? m_content_blocker_social_embed_tag_mask | bit : m_content_blocker_social_embed_tag_mask & ~bit;
    if (new_mask == m_content_blocker_social_embed_tag_mask)
        return;

    m_content_blocker_social_embed_tag_mask = new_mask;
    persist_settings();
    for (auto& observer : m_observers)
        observer.content_blocker_settings_changed();
}

void Settings::set_content_blocker_list_enabled(StringView identifier, bool enabled)
{
    for (auto& list : m_content_blocker_lists) {
        if (list.identifier != identifier || list.enabled == enabled)
            continue;
        list.enabled = enabled;
        persist_settings();
        for (auto& observer : m_observers)
            observer.content_blocker_settings_changed();
        return;
    }
}

String Settings::add_content_blocker_list(String name, Optional<URL::URL> url)
{
    auto identifier = generate_content_blocker_list_identifier();
    m_content_blocker_lists.append({ identifier, move(name), move(url) });
    persist_settings();
    for (auto& observer : m_observers)
        observer.content_blocker_settings_changed();
    return identifier;
}

String Settings::generate_content_blocker_list_identifier() const
{
    String identifier;
    do {
        identifier = MUST(String::formatted("list-{:016x}", get_random<u64>()));
    } while (content_blocker_list(identifier).has_value());
    return identifier;
}

ErrorOr<void> Settings::add_content_blocker_list_checked(String identifier, String name, Optional<URL::URL> url)
{
    if (identifier.is_empty() || content_blocker_list(identifier).has_value())
        return Error::from_string_literal("Content blocker list identifier is invalid or already in use");
    if (name.is_empty() || name.bytes().size() > maximum_content_blocker_list_name_size)
        return Error::from_string_literal("Content blocker list name is invalid or too long");

    m_content_blocker_lists.append({ identifier, move(name), move(url) });
    ArmedScopeGuard rollback = [&] { m_content_blocker_lists.remove_all_matching([&](auto const& list) { return list.identifier == identifier; }); };

    TRY(write_settings_json_atomically(m_settings_path, serialize_json(), {}));
    rollback.disarm();
    notify_persisted(serialize_json());
    for (auto& observer : m_observers)
        observer.content_blocker_settings_changed();
    return {};
}

bool Settings::remove_content_blocker_list(StringView identifier)
{
    auto removed = m_content_blocker_lists.remove_all_matching([&](auto const& list) { return !list.built_in && list.identifier == identifier; });
    if (!removed)
        return false;
    persist_settings();
    for (auto& observer : m_observers)
        observer.content_blocker_settings_changed();
    return true;
}

void Settings::set_custom_content_blocker_filters(String filters)
{
    if (m_custom_content_blocker_filters == filters)
        return;
    m_custom_content_blocker_filters = move(filters);
    persist_settings();
    for (auto& observer : m_observers)
        observer.content_blocker_settings_changed();
}

ErrorOr<void> Settings::set_dynamic_content_blocking_rules(String rules)
{
    if (rules.bytes().size() > maximum_dynamic_content_blocker_rules_size)
        return Error::from_string_literal("Dynamic rules are larger than 1 MiB");

    Web::DynamicContentBlockingRules validator;
    auto imported = TRY(validator.replace_rules(rules));
    if (!imported.diagnostics.is_empty()) {
        return Error::from_string_literal("Dynamic rules contain an invalid line");
    }
    if (m_dynamic_content_blocking_rules == rules)
        return {};

    auto settings_json = serialize_json();
    auto content_blockers = settings_json.as_object().get_object(CONTENT_BLOCKERS_KEY);
    VERIFY(content_blockers.has_value());
    content_blockers->set(CONTENT_BLOCKER_DYNAMIC_RULES_KEY, rules);
    settings_json.as_object().set(CONTENT_BLOCKERS_KEY, move(*content_blockers));
    TRY(write_json_file(m_settings_path, settings_json));

    m_dynamic_content_blocking_rules = move(rules);
    for (auto& observer : m_observers)
        observer.content_blocker_settings_changed();
    return {};
}

Vector<String> Settings::parse_dns_exceptions(JsonValue const& exceptions)
{
    Vector<String> domains;
    if (!exceptions.is_array())
        return domains;

    exceptions.as_array().for_each([&](JsonValue const& exception) {
        if (!exception.is_string())
            return;

        // "*.example.com", ".example.com" and "example.com." all mean example.com and the names within it.
        auto domain = exception.as_string().bytes_as_string_view().trim_whitespace();
        if (domain.starts_with("*."sv))
            domain = domain.substring_view(2);
        domain = domain.trim("."sv);

        // A name in another script is looked up by its ASCII form, which is what the resolver compares these to.
        // NB: Names that hosts have without being hostnames, such as ones with an underscore, are as good here.
        auto ascii_domain = Unicode::IDNA::to_ascii(Utf8View { domain }, { .check_hyphens = Unicode::IDNA::CheckHyphens::No, .verify_dns_length = Unicode::IDNA::VerifyDnsLength::No });
        if (ascii_domain.is_error())
            return;
        // NB: Some full stops, such as U+3002, only become ones here.
        domain = ascii_domain.value().bytes_as_string_view().trim("."sv);

        auto is_domain = !domain.is_empty() && all_of(domain, [](char c) { return is_ascii_alphanumeric(c) || c == '-' || c == '_' || c == '.'; }) && !domain.contains(".."sv);
        if (!is_domain)
            return;

        auto lowercase_domain = domain.to_ascii_lowercase_string();
        if (!domains.contains_slow(lowercase_domain))
            domains.append(move(lowercase_domain));
    });
    return domains;
}

void Settings::set_dns_exceptions(Vector<String> exceptions)
{
    if (m_dns_exceptions == exceptions)
        return;
    m_dns_exceptions = move(exceptions);
    persist_settings();

    for (auto& observer : m_observers)
        observer.dns_settings_changed();
}

void Settings::set_dns_settings(DNSSettings const& dns_settings, bool override_by_command_line, bool is_automatic)
{
    m_dns_settings = dns_settings;
    m_dns_settings_are_automatic = is_automatic && !dns_settings.has<SystemDNS>();
    m_dns_override_by_command_line = override_by_command_line;

    if (!override_by_command_line)
        persist_settings();

    for (auto& observer : m_observers)
        observer.dns_settings_changed();
}

JsonValue const& Settings::config_variable(ConfigVariableID id) const
{
    return m_config_variables[static_cast<size_t>(id)];
}

bool Settings::config_variable_as_bool(ConfigVariableID id) const
{
    auto const& variable = config_variable_definition(id);
    VERIFY(variable.default_value.is_bool());

    auto value = config_variable(id).get_bool();
    VERIFY(value.has_value());
    return *value;
}

void Settings::set_config_variable(ConfigVariableID id, JsonValue value)
{
    auto const& variable = config_variable_definition(id);
    if (!config_variable_value_is_valid(variable, value))
        return;

    if (m_config_variables[static_cast<size_t>(id)].equals(value))
        return;

    m_config_variables[static_cast<size_t>(id)] = move(value);
    persist_settings();

    for (auto& observer : m_observers)
        observer.config_variable_changed(id);
}

void Settings::set_config_variable(StringView name, JsonValue const& value)
{
    auto id = config_variable_id_from_name(name);
    if (!id.has_value())
        return;

    set_config_variable(*id, value);
}

void Settings::notify_persisted(JsonValue const& settings)
{
    if (m_transport) {
        auto json = settings.serialized();
        FFI::webview_gribble_settings_replace(m_transport->settings, ffi_bytes(json), false);
    }
    if (on_persist)
        on_persist();
}

void Settings::persist_settings()
{
    auto settings = serialize_json();
    if (m_transport) {
        auto json = settings.serialized();
        auto changes = FFI::webview_gribble_settings_replace(m_transport->settings, ffi_bytes(json), true);
        if (m_last_save_failed != changes.save_failed) {
            m_last_save_failed = changes.save_failed;
            for (auto& observer : m_observers)
                observer.save_failure_changed();
        }
        if (on_persist)
            on_persist();
        return;
    }

    if (!m_settings_path.is_empty()) {
        if (auto result = write_settings_file(settings); result.is_error())
            warnln("Unable to persist Ladybird settings: {}", result.error());
    }

    notify_persisted(settings);
}

ErrorOr<void> Settings::write_settings_file(JsonValue const& settings)
{
    auto result = write_json_file(m_settings_path, settings);

    if (m_last_save_failed != result.is_error()) {
        m_last_save_failed = result.is_error();
        for (auto& observer : m_observers)
            observer.save_failure_changed();
    }

    return result;
}

void Settings::add_observer(Badge<SettingsObserver>, SettingsObserver& observer)
{
    m_observers.append(observer);
}

void Settings::remove_observer(Badge<SettingsObserver>, SettingsObserver& observer)
{
    auto was_removed = m_observers.remove_first_matching([&](auto const& candidate) {
        return &candidate == &observer;
    });
    VERIFY(was_removed);
}

SettingsObserver::SettingsObserver()
    : SettingsObserver(Application::settings())
{
}

SettingsObserver::SettingsObserver(Settings& settings)
    : m_settings(settings)
{
    m_settings->add_observer({}, *this);
}

SettingsObserver::~SettingsObserver()
{
    if (m_settings)
        m_settings->remove_observer({}, *this);
}

}
