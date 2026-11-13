/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/JsonObject.h>
#include <AK/LexicalPath.h>
#include <AK/StdLibExtras.h>
#include <LibCore/File.h>
#include <LibCore/StandardPaths.h>
#include <LibCore/System.h>
#include <LibFileSystem/FileSystem.h>
#include <LibTest/TestCase.h>
#include <LibWebCommon/Interaction/MouseConfiguration.h>
#include <LibWebView/Settings.h>

static ByteString mouse_settings_path()
{
    return LexicalPath::join(Core::StandardPaths::tempfile_directory(), ByteString::formatted("test-mouse-settings-{}.json", Core::System::getpid())).string();
}

static void remove_mouse_settings_file()
{
    if (FileSystem::exists(mouse_settings_path()))
        MUST(FileSystem::remove(mouse_settings_path(), FileSystem::RecursionMode::Disallowed));
}

static ByteString read_mouse_settings_file()
{
    auto file = MUST(Core::File::open(mouse_settings_path(), Core::File::OpenMode::Read));
    return ByteString::copy(MUST(file->read_until_eof()));
}

TEST_CASE(mouse_settings_default_persist_and_reopen)
{
    remove_mouse_settings_file();
    {
        auto settings = WebView::Settings::create(mouse_settings_path());
        EXPECT_EQ(settings.mouse_settings().mode, Web::Interaction::MouseInteractionMode::Gestures);
        auto gesture_settings = settings.gesture_settings();
        gesture_settings.enabled = false;
        gesture_settings.threshold = 34.0;
        MUST(settings.set_gesture_settings(move(gesture_settings)));
        auto updated = settings.mouse_settings();
        updated.mode = Web::Interaction::MouseInteractionMode::Radial;
        updated.radial.dead_zone = 34;
        MUST(settings.set_mouse_settings(move(updated)));
    }
    auto reloaded = WebView::Settings::create(mouse_settings_path());
    EXPECT_EQ(reloaded.mouse_settings().mode, Web::Interaction::MouseInteractionMode::Radial);
    EXPECT_EQ(reloaded.mouse_settings().radial.dead_zone, 34.0);
    EXPECT(!reloaded.gesture_settings().enabled);
    EXPECT_EQ(reloaded.gesture_settings().threshold, 34.0);
    auto mode = reloaded.mouse_settings();
    mode.mode = Web::Interaction::MouseInteractionMode::Native;
    MUST(reloaded.set_mouse_settings(move(mode)));
    mode = reloaded.mouse_settings();
    mode.mode = Web::Interaction::MouseInteractionMode::Gestures;
    MUST(reloaded.set_mouse_settings(move(mode)));
    EXPECT(!reloaded.gesture_settings().enabled);
    EXPECT_EQ(reloaded.gesture_settings().threshold, 34.0);
    remove_mouse_settings_file();
}

TEST_CASE(invalid_mouse_settings_keep_previous_value_and_storage)
{
    remove_mouse_settings_file();
    auto settings = WebView::Settings::create(mouse_settings_path());
    auto seeded = settings.mouse_settings();
    seeded.mode = Web::Interaction::MouseInteractionMode::Native;
    seeded.radial.dead_zone = 39;
    MUST(settings.set_mouse_settings(move(seeded)));
    auto bytes_before = read_mouse_settings_file();
    auto previous = settings.mouse_settings();
    auto invalid = previous;
    invalid.radial.radius = 999;
    EXPECT(settings.set_mouse_settings(move(invalid)).is_error());
    EXPECT_EQ(settings.mouse_settings().mode, previous.mode);
    EXPECT_EQ(settings.mouse_settings().radial.radius, previous.radial.radius);
    EXPECT_EQ(settings.mouse_settings().radial.dead_zone, 39.0);
    EXPECT_EQ(read_mouse_settings_file(), bytes_before);
    auto reloaded = WebView::Settings::create(mouse_settings_path());
    EXPECT_EQ(reloaded.mouse_settings().mode, Web::Interaction::MouseInteractionMode::Native);
    EXPECT_EQ(reloaded.mouse_settings().radial.dead_zone, 39.0);
    remove_mouse_settings_file();
}

TEST_CASE(mouse_settings_mirror_forwards_candidate_and_notifies_observer)
{
    auto settings = WebView::Settings::create_from_json(MUST(JsonValue::from_string("{}"sv)));
    auto updated = settings.mouse_settings();
    updated.mode = Web::Interaction::MouseInteractionMode::Native;
    updated.radial.entries[0].command = "COMMAND_FROM_FUTURE"_string;
    size_t persist_count = 0;
    JsonValue submitted;
    settings.on_persist = [&](JsonValue const& candidate) { ++persist_count; submitted = candidate; };
    struct Observer final : WebView::SettingsObserver {
        explicit Observer(WebView::Settings& settings) : SettingsObserver(settings) { }
        virtual void mouse_settings_changed() override { ++change_count; }
        size_t change_count { 0 };
    } observer(settings);

    MUST(settings.set_mouse_settings(move(updated)));
    EXPECT_EQ(persist_count, 1u);
    EXPECT_EQ(observer.change_count, 1u);
    auto saved = submitted.as_object().get("mouse"sv);
    EXPECT(saved.has_value());
    if (saved.has_value()) {
        auto decoded = MUST(Web::Interaction::decode_mouse_configuration(saved->serialized()));
        EXPECT_EQ(decoded.mode, Web::Interaction::MouseInteractionMode::Native);
        EXPECT_EQ(decoded.radial.entries[0].command, "COMMAND_FROM_FUTURE"sv);
    }
}

TEST_CASE(mouse_settings_write_failure_keeps_previous_state_and_sends_no_observer)
{
    auto settings = WebView::Settings::create(Core::StandardPaths::tempfile_directory());
    auto previous_mode = settings.mouse_settings().mode;
    auto updated = settings.mouse_settings();
    updated.mode = Web::Interaction::MouseInteractionMode::Native;
    size_t persist_count = 0;
    settings.on_persist = [&](JsonValue const&) { ++persist_count; };
    struct Observer final : WebView::SettingsObserver {
        explicit Observer(WebView::Settings& settings) : SettingsObserver(settings) { }
        virtual void mouse_settings_changed() override { ++change_count; }
        size_t change_count { 0 };
    } observer(settings);

    EXPECT(settings.set_mouse_settings(move(updated)).is_error());
    EXPECT_EQ(settings.mouse_settings().mode, previous_mode);
    EXPECT_EQ(persist_count, 0u);
    EXPECT_EQ(observer.change_count, 0u);
}

TEST_CASE(invalid_stored_mouse_settings_fall_back_to_defaults)
{
    auto settings = WebView::Settings::create_from_json(MUST(JsonValue::from_string(R"({"mouse":{"version":1,"mode":"radial","radial":{"radius":999}}})"sv)));
    EXPECT_EQ(settings.mouse_settings().mode, Web::Interaction::MouseInteractionMode::Gestures);
    EXPECT_EQ(settings.mouse_settings().radial.radius, 110.0);
}
