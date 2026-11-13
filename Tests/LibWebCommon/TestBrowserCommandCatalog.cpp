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
        "COMMAND_PAGE_REWIND"sv, "COMMAND_PAGE_FAST_FORWARD"sv, "COMMAND_TAB_NEXT"sv,
        "COMMAND_TAB_PREVIOUS"sv, "COMMAND_HIBERNATE_BACKGROUND_TABS"sv,
        "COMMAND_PAGE_VIEW_SOURCE"sv, "COMMAND_PAGE_FIND"sv, "COMMAND_PAGE_RELOAD_BYPASS_CACHE"sv,
        "COMMAND_PAGE_REPORT_ISSUE"sv, "COMMAND_PAGE_FIND_NEXT"sv, "COMMAND_PAGE_FIND_PREVIOUS"sv,
        "COMMAND_EDIT_UNDO"sv, "COMMAND_EDIT_REDO"sv, "COMMAND_EDIT_CUT"sv, "COMMAND_EDIT_COPY"sv,
        "COMMAND_EDIT_PASTE"sv, "COMMAND_EDIT_PASTE_PLAIN_TEXT"sv, "COMMAND_EDIT_SELECT_ALL"sv,
        "COMMAND_PAGE_ZOOM_IN"sv,
        "COMMAND_PAGE_ZOOM_OUT"sv, "COMMAND_PAGE_ZOOM_RESET"sv, "COMMAND_PAGE_TOGGLE_FORCE_DARK"sv,
        "COMMAND_PAGE_TOGGLE_BOOKMARK"sv, "COMMAND_PAGE_COPY_URL"sv, "COMMAND_SITE_TOGGLE_CONTENT_BLOCKER"sv,
        "COMMAND_TAB_FOCUS_ADDRESS"sv,
        "COMMAND_TAB_EDIT_ADDRESS"sv, "COMMAND_TAB_RENAME"sv, "COMMAND_TAB_DUPLICATE"sv,
        "COMMAND_TAB_TOGGLE_PIN"sv, "COMMAND_TAB_TOGGLE_MUTE"sv, "COMMAND_TAB_CREATE_STACK"sv,
        "COMMAND_STACK_RENAME"sv, "COMMAND_STACK_CLOSE"sv, "COMMAND_STACK_OPEN_FOREGROUND_TAB"sv,
        "COMMAND_STACK_OPEN_BACKGROUND_TAB"sv, "COMMAND_STACK_COPY_URLS"sv, "COMMAND_STACK_UNGROUP"sv,
        "COMMAND_STACK_HIBERNATE_BACKGROUND"sv, "COMMAND_OPEN_SETTINGS"sv, "COMMAND_OPEN_DOWNLOADS"sv,
        "COMMAND_OPEN_ABOUT"sv, "COMMAND_OPEN_CUSTOMIZATIONS"sv, "COMMAND_TOGGLE_MENU_BAR"sv, "COMMAND_OPEN_HISTORY"sv,
        "COMMAND_TOGGLE_BOOKMARKS_BAR"sv, "COMMAND_TOGGLE_SIDEBAR"sv, "COMMAND_TOGGLE_FULLSCREEN"sv,
    };
    for (auto id : legacy_ids)
        EXPECT(browser_command_by_id(id).has_value());

    auto link_command = browser_command_by_id("COMMAND_NEW_BACKGROUND_TAB_LINK"sv);
    VERIFY(link_command.has_value());
    EXPECT(link_command->required_contexts & BrowserCommandHoveredLink);
}
