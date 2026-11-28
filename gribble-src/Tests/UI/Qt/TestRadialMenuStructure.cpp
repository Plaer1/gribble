/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibTest/TestCase.h>
#include <UI/Qt/RadialMenuStructure.h>

using namespace Ladybird;

TEST_CASE(radial_homes_have_a_fixed_order_and_semantic_action_groups)
{
    constexpr RadialHome expected[] {
        RadialHome::Navigation,
        RadialHome::Context,
        RadialHome::Page,
        RadialHome::TabsAndStacks,
        RadialHome::SiteControls,
        RadialHome::Tools,
        RadialHome::Shortcuts,
    };
    ASSERT(radial_home_count() == sizeof(expected) / sizeof(expected[0]));
    for (size_t index = 0; index < radial_home_count(); ++index)
        EXPECT(radial_home_descriptor(index).id == expected[index]);

    EXPECT(radial_home_for_native_action(ActionID::Reload) == RadialHome::Navigation);
    EXPECT(radial_home_for_native_action(ActionID::ReloadBypassingCache) == RadialHome::Navigation);
    EXPECT(radial_home_for_native_action(ActionID::OpenInNewTab) == RadialHome::Context);
    EXPECT(radial_home_for_native_action(ActionID::BlockElement) == RadialHome::SiteControls);
    EXPECT(radial_home_for_native_action(ActionID::TemporarilyHideElement) == RadialHome::SiteControls);
    EXPECT(radial_home_for_native_action(ActionID::InspectElement) == RadialHome::Tools);
    EXPECT(radial_home_for_native_action(ActionID::OpenSettingsPage) == RadialHome::Tools);
}

TEST_CASE(radial_builtin_homes_require_the_original_entry_identity)
{
    auto back_home = radial_home_for_builtin_entry("default-back"sv, "COMMAND_PAGE_BACK"sv, true);
    ASSERT(back_home.has_value());
    EXPECT(*back_home == RadialHome::Navigation);
    auto reload_home = radial_home_for_builtin_entry("default-reload"sv, "COMMAND_PAGE_REFRESH"sv, true);
    ASSERT(reload_home.has_value());
    EXPECT(*reload_home == RadialHome::Navigation);
    auto new_tab_home = radial_home_for_builtin_entry("default-new-tab"sv, "COMMAND_NEW_TAB"sv, true);
    ASSERT(new_tab_home.has_value());
    EXPECT(*new_tab_home == RadialHome::TabsAndStacks);
    auto settings_home = radial_home_for_builtin_entry("default-settings"sv, "COMMAND_OPEN_SETTINGS"sv, true);
    ASSERT(settings_home.has_value());
    EXPECT(*settings_home == RadialHome::Tools);
    auto block_site_home
        = radial_home_for_builtin_entry("default-block-site"sv, "COMMAND_SITE_TOGGLE_CONTENT_BLOCKER"sv, true);
    ASSERT(block_site_home.has_value());
    EXPECT(*block_site_home == RadialHome::SiteControls);

    EXPECT(!radial_home_for_builtin_entry("default-reload"sv, "COMMAND_OPEN_SETTINGS"sv, true).has_value());
    EXPECT(!radial_home_for_builtin_entry("default-settings"sv, "COMMAND_OPEN_SETTINGS"sv, false).has_value());
    EXPECT(!radial_home_for_builtin_entry("custom-folder"sv, "COMMAND_PAGE_BACK"sv, true).has_value());
}

TEST_CASE(radial_native_aliases_use_action_identity_and_keep_hard_reload_distinct)
{
    auto back = radial_native_action_for_command("COMMAND_PAGE_BACK"sv);
    auto forward = radial_native_action_for_command("COMMAND_PAGE_FORWARD"sv);
    auto reload = radial_native_action_for_command("COMMAND_PAGE_REFRESH"sv);
    auto settings = radial_native_action_for_command("COMMAND_OPEN_SETTINGS"sv);
    ASSERT(back.has_value());
    ASSERT(forward.has_value());
    ASSERT(reload.has_value());
    ASSERT(settings.has_value());
    EXPECT(*back == ActionID::NavigateBack);
    EXPECT(*forward == ActionID::NavigateForward);
    EXPECT(*reload == ActionID::Reload);
    EXPECT(*settings == ActionID::OpenSettingsPage);
    EXPECT(*reload != ActionID::ReloadBypassingCache);
    EXPECT(!radial_native_action_for_command("COMMAND_NEW_TAB"sv).has_value());
    EXPECT(radial_builtin_alias_matches_native_action(
        "default-back"sv, "COMMAND_PAGE_BACK"sv, true, ActionID::NavigateBack));
    EXPECT(!radial_builtin_alias_matches_native_action(
        "default-back"sv, "COMMAND_PAGE_BACK"sv, true, ActionID::NavigateForward));
    EXPECT(!radial_builtin_alias_matches_native_action(
        "custom-back"sv, "COMMAND_PAGE_BACK"sv, true, ActionID::NavigateBack));
    EXPECT(!radial_builtin_alias_matches_native_action(
        "default-back"sv, "COMMAND_PAGE_BACK"sv, false, ActionID::NavigateBack));
}
