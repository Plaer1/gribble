/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/HashTable.h>
#include <AK/String.h>
#include <LibTest/TestCase.h>
#include <LibWebCommon/Interaction/BrowserCommandCatalog.h>

TEST_CASE(browser_command_catalog_is_unique_stable_and_context_typed)
{
    using namespace Web::Interaction;
    constexpr u16 all_contexts = BrowserCommandWindow | BrowserCommandActiveTab | BrowserCommandHoveredLink
        | BrowserCommandSelectedText | BrowserCommandSiteHost | BrowserCommandBookmarkItem | BrowserCommandImage
        | BrowserCommandMedia | BrowserCommandDebugTools | BrowserCommandStack;

    HashTable<String> ids;
    for (auto const& command : browser_command_catalog()) {
        EXPECT(!command.id.is_empty());
        EXPECT(!command.label.is_empty());
        EXPECT(!command.description.is_empty());
        EXPECT_EQ(command.required_contexts & ~all_contexts, 0);
        EXPECT(ids.set(MUST(String::from_utf8(command.id))) == HashSetResult::InsertedNewEntry);
    }

    constexpr StringView legacy_ids[] {
        "COMMAND_PAGE_BACK"sv, "COMMAND_PAGE_FORWARD"sv, "COMMAND_PAGE_REFRESH"sv, "COMMAND_STOP_PAGE"sv,
        "COMMAND_CLOSE_TAB"sv, "COMMAND_TAB_REOPEN_RECENTLY_CLOSED"sv, "COMMAND_NEW_TAB"sv,
        "COMMAND_NEW_BACKGROUND_TAB"sv, "COMMAND_NEW_TAB_LINK"sv, "COMMAND_NEW_BACKGROUND_TAB_LINK"sv,
        "COMMAND_COPY_HOVERED_LINK_URL"sv, "COMMAND_DOWNLOAD_HOVERED_LINK"sv, "COMMAND_SAVE_HOVERED_LINK_AS"sv,
        "COMMAND_OPEN_HOVERED_LINK_IN_NEW_WINDOW"sv, "COMMAND_OPEN_HOVERED_LINK_IN_PRIVATE_WINDOW"sv,
    };
    for (auto id : legacy_ids)
        EXPECT(browser_command_by_id(id).has_value());

    constexpr StringView stage04_ids[] {
        "COMMAND_STACK_MOVE_TO_NEW_WINDOW"sv,
        "COMMAND_OPEN_MAGIC_BOX"sv,
        "COMMAND_OPEN_COLOR_SCHEME_CHOOSER"sv, "COMMAND_OPEN_CONTRAST_CHOOSER"sv, "COMMAND_OPEN_MOTION_CHOOSER"sv,
        "COMMAND_OPEN_USER_AGENT_CHOOSER"sv, "COMMAND_OPEN_NAVIGATOR_MODE_CHOOSER"sv,
    };
    for (auto id : stage04_ids)
        EXPECT(browser_command_by_id(id).has_value());

    auto link_command = browser_command_by_id("COMMAND_NEW_BACKGROUND_TAB_LINK"sv);
    VERIFY(link_command.has_value());
    EXPECT(link_command->required_contexts & BrowserCommandHoveredLink);
    EXPECT(!browser_command_by_id("COMMAND_NOT_A_REAL_BROWSER_COMMAND"sv).has_value());
}
