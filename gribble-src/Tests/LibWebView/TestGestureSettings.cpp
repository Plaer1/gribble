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
#include <LibWebCommon/Interaction/GestureConfiguration.h>
#include <LibWebView/Settings.h>
#include <LibWebView/Utilities.h>

static ByteString settings_path()
{
    return LexicalPath::join(Core::StandardPaths::tempfile_directory(), ByteString::formatted("test-gesture-settings-{}.json", Core::System::getpid())).string();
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

TEST_CASE(gesture_settings_use_defaults_and_survive_reopen)
{
    remove_settings_file();
    {
        auto settings = WebView::Settings::create(settings_path());
        EXPECT_EQ(settings.gesture_settings().threshold, 20.0);
        auto updated = settings.gesture_settings();
        updated.alt_left_enabled = true;
        updated.threshold = 32.0;
        MUST(settings.set_gesture_settings(move(updated)));
    }

    auto reloaded = WebView::Settings::create(settings_path());
    EXPECT(reloaded.gesture_settings().alt_left_enabled);
    EXPECT_EQ(reloaded.gesture_settings().threshold, 32.0);
    EXPECT_EQ(reloaded.gesture_settings().bindings.size(), Web::Interaction::default_gesture_configuration().bindings.size());
    remove_settings_file();
}

TEST_CASE(invalid_gesture_settings_leave_previous_value_and_file_intact)
{
    remove_settings_file();
    auto settings = WebView::Settings::create(settings_path());
    auto previous = settings.gesture_settings();
    auto invalid = previous;
    invalid.bindings.append(invalid.bindings[0]);
    auto result = settings.set_gesture_settings(move(invalid));
    EXPECT(result.is_error());
    EXPECT_EQ(settings.gesture_settings().bindings.size(), previous.bindings.size());
    EXPECT_EQ(settings.gesture_settings().threshold, previous.threshold);

    auto reloaded = WebView::Settings::create(settings_path());
    EXPECT_EQ(reloaded.gesture_settings().bindings.size(), previous.bindings.size());
    EXPECT_EQ(reloaded.gesture_settings().threshold, previous.threshold);
    remove_settings_file();
}

TEST_CASE(gesture_settings_write_failure_keeps_previous_value)
{
    auto settings = WebView::Settings::create(Core::StandardPaths::tempfile_directory());
    auto previous = settings.gesture_settings();
    auto updated = previous;
    updated.enabled = false;
    size_t persist_count = 0;
    settings.on_persist = [&] { ++persist_count; };
    struct Observer : WebView::SettingsObserver {
        explicit Observer(WebView::Settings& settings)
            : SettingsObserver(settings)
        {
        }
        virtual void gesture_settings_changed() override { ++changes; }
        size_t changes { 0 };
    } observer(settings);

    auto result = settings.set_gesture_settings(move(updated));
    EXPECT(result.is_error());
    EXPECT(settings.gesture_settings().enabled);
    EXPECT_EQ(persist_count, 0u);
    EXPECT_EQ(observer.changes, 0u);
}

TEST_CASE(gesture_settings_mirror_submits_candidate_without_file_path)
{
    auto empty_json = MUST(JsonValue::from_string("{}"sv));
    auto settings = WebView::Settings::create_from_json(empty_json);
    auto updated = settings.gesture_settings();
    updated.enabled = false;
    updated.threshold = 31.0;

    size_t persist_count = 0;
    JsonValue submitted_settings;
    settings.on_persist = [&] {
        auto candidate = settings.serialize_json();
        ++persist_count;
        submitted_settings = candidate;
    };
    struct Observer : WebView::SettingsObserver {
        explicit Observer(WebView::Settings& settings)
            : SettingsObserver(settings)
        {
        }
        virtual void gesture_settings_changed() override { ++changes; }
        size_t changes { 0 };
    } observer(settings);

    MUST(settings.set_gesture_settings(move(updated)));

    EXPECT(!settings.gesture_settings().enabled);
    EXPECT_EQ(settings.gesture_settings().threshold, 31.0);
    EXPECT_EQ(persist_count, 1u);
    EXPECT_EQ(observer.changes, 1u);
    auto serialized_gestures = submitted_settings.as_object().get("gestures"sv);
    EXPECT(serialized_gestures.has_value());
    if (serialized_gestures.has_value()) {
        auto decoded = Web::Interaction::decode_gesture_configuration(serialized_gestures->serialized());
        EXPECT(!decoded.is_error());
        if (!decoded.is_error()) {
            EXPECT(!decoded.value().enabled);
            EXPECT_EQ(decoded.value().threshold, 31.0);
        }
    }
}

TEST_CASE(write_json_file_rejects_empty_path)
{
    EXPECT(WebView::write_json_file({}, JsonValue {}).is_error());
}

TEST_CASE(invalid_stored_gesture_settings_fall_back_to_defaults)
{
    remove_settings_file();
    write_settings_file(R"({"gestures":{"version":99,"bindings":[]}})"sv);
    auto settings = WebView::Settings::create(settings_path());
    EXPECT(settings.gesture_settings().enabled);
    EXPECT(settings.gesture_settings().right_button_enabled);
    EXPECT_EQ(settings.gesture_settings().threshold, 20.0);
    EXPECT_EQ(settings.gesture_settings().bindings.size(), Web::Interaction::default_gesture_configuration().bindings.size());
    remove_settings_file();
}
