/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/JsonValue.h>
#include <LibTest/TestCase.h>
#include <LibWebCommon/Appearance/PageAppearance.h>

TEST_CASE(default_options_are_available_through_the_native_api)
{
    auto response = MUST(Web::Appearance::process(MUST(JsonValue::from_string(R"({"operation":"defaults"})"sv))));
    EXPECT(response.as_object().get_bool("ok"sv).value_or(false));
    auto options = response.as_object().get_object("options"sv);
    VERIFY(options.has_value());
    EXPECT_EQ(options->get_integer<u32>("version"sv).value(), 1u);
    EXPECT_EQ(options->get_object("theme"sv).value().get_string("engine"sv).value(), "dynamicTheme"sv);
}

TEST_CASE(theme_edits_are_rejected_atomically_when_out_of_range)
{
    auto invalid = MUST(Web::Appearance::process(MUST(JsonValue::from_string(R"({"operation":"normalize","options":{"theme":{"brightness":201}}})"sv))));
    EXPECT(!invalid.as_object().get_bool("ok"sv).value_or(true));
    EXPECT(invalid.as_object().get_string("error"sv).has_value());

    auto valid = MUST(Web::Appearance::process(MUST(JsonValue::from_string(R"({"operation":"normalize","options":{"theme":{"brightness":125.5}}})"sv))));
    EXPECT(valid.as_object().get_bool("ok"sv).value_or(false));
    EXPECT_EQ(valid.as_object().get_object("options"sv)->get_object("theme"sv)->get_double_with_precision_loss("brightness"sv).value(), 125.5);
}

TEST_CASE(compatibility_data_load_and_evaluate_preserve_frame_context)
{
    JsonObject files;
    files.set("dark-sites.config"sv, "dark.example"sv);
    files.set("detector-hints.config"sv, "example.com\n\nNO DARK THEME\n"sv);
    files.set("dynamic-theme-fixes.config"sv, "*\n\nCSS\nbody { color: ${#fff}; }\n"sv);
    files.set("inversion-fixes.config"sv, "example.com\n\nNO INVERT\nimg.keep\n"sv);
    files.set("static-themes.config"sv, "*\n\nNO COMMON\n"sv);
    files.set("color-schemes.drconf"sv, "Default\n\nDARK\nbackground: #181a1b\ntext: #e8e6e3\n\nLIGHT\nbackground: #dcdad7\ntext: #181a1b\n"sv);

    JsonObject load;
    load.set("operation"sv, "loadData"sv);
    load.set("files"sv, move(files));
    auto loaded = MUST(Web::Appearance::process(JsonValue(move(load))));
    EXPECT(loaded.as_object().get_bool("ok"sv).value_or(false));
    auto data_id = loaded.as_object().get_string("dataId"sv);
    VERIFY(data_id.has_value());

    auto default_response = MUST(Web::Appearance::process(MUST(JsonValue::from_string(R"({"operation":"defaults"})"sv))));
    JsonObject evaluate;
    evaluate.set("operation"sv, "evaluate"sv);
    evaluate.set("dataId"sv, *data_id);
    evaluate.set("options"sv, *default_response.as_object().get_object("options"sv));
    evaluate.set("url"sv, "https://www.example.com/"sv);
    evaluate.set("topURL"sv, "https://example.com/"sv);
    evaluate.set("isTopFrame"sv, false);
    evaluate.set("enabled"sv, true);
    evaluate.set("systemDark"sv, false);
    evaluate.set("localMinutes"sv, 600);
    evaluate.set("utcMillis"sv, 0);
    evaluate.set("timezoneOffsetMinutes"sv, 0);
    auto evaluated = MUST(Web::Appearance::process(JsonValue(move(evaluate))));
    EXPECT(evaluated.as_object().get_bool("ok"sv).value_or(false));
    EXPECT_EQ(evaluated.as_object().get_bool("isTopFrame"sv).value(), false);
    EXPECT_EQ(evaluated.as_object().get_array("noInvert"sv)->size(), 1u);
}
