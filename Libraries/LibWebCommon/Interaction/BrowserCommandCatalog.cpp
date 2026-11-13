/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibWebCommon/Interaction/BrowserCommandCatalog.h>

namespace Web::Interaction {

static constexpr BrowserCommandDescriptor commands[] {
    { "COMMAND_PAGE_BACK"sv, "Back"sv, "Navigation"sv, "Go back in the active tab's history."sv, BrowserCommandWindow | BrowserCommandActiveTab },
    { "COMMAND_PAGE_FORWARD"sv, "Forward"sv, "Navigation"sv, "Go forward in the active tab's history."sv, BrowserCommandWindow | BrowserCommandActiveTab },
    { "COMMAND_PAGE_REFRESH"sv, "Reload"sv, "Navigation"sv, "Reload the active page."sv, BrowserCommandWindow | BrowserCommandActiveTab },
    { "COMMAND_STOP_PAGE"sv, "Stop loading"sv, "Navigation"sv, "Stop the active page's current load."sv, BrowserCommandWindow | BrowserCommandActiveTab },
    { "COMMAND_CLOSE_TAB"sv, "Close tab"sv, "Tabs"sv, "Close the active tab using the normal close safeguards."sv, BrowserCommandWindow | BrowserCommandActiveTab },
    { "COMMAND_TAB_REOPEN_RECENTLY_CLOSED"sv, "Reopen closed tab"sv, "Tabs"sv, "Reopen the most recently closed tab in this window."sv, BrowserCommandWindow | BrowserCommandActiveTab },
    { "COMMAND_NEW_TAB"sv, "New foreground tab"sv, "Tabs"sv, "Open the configured new-tab page in a foreground tab."sv, BrowserCommandWindow | BrowserCommandActiveTab },
    { "COMMAND_NEW_BACKGROUND_TAB"sv, "New background tab"sv, "Tabs"sv, "Open the configured new-tab page in a background tab."sv, BrowserCommandWindow | BrowserCommandActiveTab },
    { "COMMAND_NEW_TAB_LINK"sv, "Open hovered link in foreground tab"sv, "Tabs"sv, "Open the currently hovered HTTP, HTTPS, file, or FTP link in a foreground tab."sv, BrowserCommandWindow | BrowserCommandActiveTab | BrowserCommandHoveredLink },
    { "COMMAND_NEW_BACKGROUND_TAB_LINK"sv, "Open hovered link in background tab"sv, "Tabs"sv, "Open the currently hovered HTTP, HTTPS, file, or FTP link in a background tab."sv, BrowserCommandWindow | BrowserCommandActiveTab | BrowserCommandHoveredLink },
    { "COMMAND_PAGE_REWIND"sv, "Rewind site history"sv, "Navigation"sv, "Return to the first page in the active site's history."sv, BrowserCommandWindow | BrowserCommandActiveTab },
    { "COMMAND_PAGE_FAST_FORWARD"sv, "Fast-forward site history"sv, "Navigation"sv, "Advance to the next page in the active site's history."sv, BrowserCommandWindow | BrowserCommandActiveTab },
    { "COMMAND_TAB_NEXT"sv, "Next tab"sv, "Tabs"sv, "Select the next tab in this window."sv, BrowserCommandWindow | BrowserCommandActiveTab },
    { "COMMAND_TAB_PREVIOUS"sv, "Previous tab"sv, "Tabs"sv, "Select the previous tab in this window."sv, BrowserCommandWindow | BrowserCommandActiveTab },
    { "COMMAND_HIBERNATE_BACKGROUND_TABS"sv, "Hibernate background tabs"sv, "Tabs"sv, "Ask the native tab lifecycle to hibernate eligible background tabs."sv, BrowserCommandWindow | BrowserCommandActiveTab },
    { "COMMAND_SITE_TOGGLE_USERSCRIPTS"sv, "Toggle userscripts for this site"sv, "Site settings"sv, "Enable or suppress future userscript execution for the active HTTP(S) site."sv, BrowserCommandWindow | BrowserCommandActiveTab | BrowserCommandSiteHost },
    { "COMMAND_SITE_TOGGLE_USER_STYLES"sv, "Toggle user styles for this site"sv, "Site settings"sv, "Enable or suppress installed user styles for the active HTTP(S) site."sv, BrowserCommandWindow | BrowserCommandActiveTab | BrowserCommandSiteHost },
    { "COMMAND_PAGE_VIEW_SOURCE"sv, "View page source"sv, "Page"sv, "Open the native source view for the active page."sv, BrowserCommandWindow | BrowserCommandActiveTab },
    { "COMMAND_PAGE_FIND"sv, "Find in page"sv, "Page"sv, "Open the native find-in-page control."sv, BrowserCommandWindow | BrowserCommandActiveTab },
    { "COMMAND_PAGE_RELOAD_BYPASS_CACHE"sv, "Reload bypassing cache"sv, "Page"sv, "Reload the active page while bypassing its cache."sv, BrowserCommandWindow | BrowserCommandActiveTab },
    { "COMMAND_PAGE_REPORT_ISSUE"sv, "Report website issue"sv, "Page"sv, "Open the native website issue report flow."sv, BrowserCommandWindow | BrowserCommandActiveTab },
    { "COMMAND_PAGE_FIND_NEXT"sv, "Find next"sv, "Page"sv, "Find the next occurrence using the native find control."sv, BrowserCommandWindow | BrowserCommandActiveTab },
    { "COMMAND_PAGE_FIND_PREVIOUS"sv, "Find previous"sv, "Page"sv, "Find the previous occurrence using the native find control."sv, BrowserCommandWindow | BrowserCommandActiveTab },
    { "COMMAND_EDIT_UNDO"sv, "Undo"sv, "Edit"sv, "Undo in the focused browser-owned editor or page."sv, BrowserCommandWindow | BrowserCommandActiveTab },
    { "COMMAND_EDIT_REDO"sv, "Redo"sv, "Edit"sv, "Redo in the focused browser-owned editor or page."sv, BrowserCommandWindow | BrowserCommandActiveTab },
    { "COMMAND_EDIT_CUT"sv, "Cut"sv, "Edit"sv, "Cut from the focused browser-owned editor or page."sv, BrowserCommandWindow | BrowserCommandActiveTab },
    { "COMMAND_EDIT_COPY"sv, "Copy"sv, "Edit"sv, "Copy from the focused browser-owned editor or page."sv, BrowserCommandWindow | BrowserCommandActiveTab },
    { "COMMAND_EDIT_PASTE"sv, "Paste"sv, "Edit"sv, "Paste into the focused browser-owned editor or page."sv, BrowserCommandWindow | BrowserCommandActiveTab },
    { "COMMAND_EDIT_PASTE_PLAIN_TEXT"sv, "Paste as plain text"sv, "Edit"sv, "Paste plain text into the focused browser-owned editor or page."sv, BrowserCommandWindow | BrowserCommandActiveTab },
    { "COMMAND_EDIT_SELECT_ALL"sv, "Select all"sv, "Edit"sv, "Select all in the focused browser-owned editor or page."sv, BrowserCommandWindow | BrowserCommandActiveTab },
    { "COMMAND_PAGE_ZOOM_IN"sv, "Zoom in"sv, "Page"sv, "Increase the active page zoom."sv, BrowserCommandWindow | BrowserCommandActiveTab },
    { "COMMAND_PAGE_ZOOM_OUT"sv, "Zoom out"sv, "Page"sv, "Decrease the active page zoom."sv, BrowserCommandWindow | BrowserCommandActiveTab },
    { "COMMAND_PAGE_ZOOM_RESET"sv, "Reset zoom"sv, "Page"sv, "Reset the active page zoom."sv, BrowserCommandWindow | BrowserCommandActiveTab },
    { "COMMAND_PAGE_TOGGLE_FORCE_DARK"sv, "Toggle force dark mode"sv, "Page"sv, "Toggle the existing per-site force-dark setting."sv, BrowserCommandWindow | BrowserCommandActiveTab | BrowserCommandSiteHost },
    { "COMMAND_SITE_TOGGLE_CONTENT_BLOCKER"sv, "Toggle content blocking for this site"sv, "Site settings"sv, "Toggle the native content-blocking site exception when the current snapshot permits it."sv, BrowserCommandWindow | BrowserCommandActiveTab | BrowserCommandSiteHost },
    { "COMMAND_PAGE_TOGGLE_BOOKMARK"sv, "Toggle bookmark"sv, "Page"sv, "Add or remove a bookmark for the active page."sv, BrowserCommandWindow | BrowserCommandActiveTab },
    { "COMMAND_PAGE_COPY_URL"sv, "Copy page URL"sv, "Page"sv, "Copy the active page URL."sv, BrowserCommandWindow | BrowserCommandActiveTab },
    { "COMMAND_TAB_FOCUS_ADDRESS"sv, "Focus address bar"sv, "Tabs"sv, "Focus the active tab's address editor."sv, BrowserCommandWindow | BrowserCommandActiveTab },
    { "COMMAND_TAB_EDIT_ADDRESS"sv, "Edit tab address inline"sv, "Tabs"sv, "Open the active tab's inline address editor when enabled in settings."sv, BrowserCommandWindow | BrowserCommandActiveTab },
    { "COMMAND_TAB_RENAME"sv, "Rename tab"sv, "Tabs"sv, "Open the native rename editor for the active tab."sv, BrowserCommandWindow | BrowserCommandActiveTab },
    { "COMMAND_TAB_DUPLICATE"sv, "Duplicate tab"sv, "Tabs"sv, "Duplicate the active tab using the native duplicate-tab behavior."sv, BrowserCommandWindow | BrowserCommandActiveTab },
    { "COMMAND_TAB_TOGGLE_PIN"sv, "Toggle tab pin"sv, "Tabs"sv, "Pin or unpin the active tab."sv, BrowserCommandWindow | BrowserCommandActiveTab },
    { "COMMAND_TAB_TOGGLE_MUTE"sv, "Toggle tab mute"sv, "Tabs"sv, "Mute or unmute the active page when it is loaded."sv, BrowserCommandWindow | BrowserCommandActiveTab },
    { "COMMAND_TAB_CREATE_STACK"sv, "Create stack from tab"sv, "Stacks"sv, "Place the active tab in a new stack."sv, BrowserCommandWindow | BrowserCommandActiveTab },
    { "COMMAND_STACK_RENAME"sv, "Rename containing stack"sv, "Stacks"sv, "Open the native name editor for the active tab's containing stack."sv, BrowserCommandWindow | BrowserCommandActiveTab | BrowserCommandStack },
    { "COMMAND_STACK_CLOSE"sv, "Close containing stack"sv, "Stacks"sv, "Close the active tab's containing stack using native close confirmation."sv, BrowserCommandWindow | BrowserCommandActiveTab | BrowserCommandStack },
    { "COMMAND_STACK_OPEN_FOREGROUND_TAB"sv, "Open foreground tab in stack"sv, "Stacks"sv, "Create and activate a new tab at the end of the containing stack."sv, BrowserCommandWindow | BrowserCommandActiveTab | BrowserCommandStack },
    { "COMMAND_STACK_OPEN_BACKGROUND_TAB"sv, "Open background tab in stack"sv, "Stacks"sv, "Create a new background tab at the end of the containing stack."sv, BrowserCommandWindow | BrowserCommandActiveTab | BrowserCommandStack },
    { "COMMAND_STACK_COPY_URLS"sv, "Copy stack URLs"sv, "Stacks"sv, "Copy the containing stack's URL list using the native formatter."sv, BrowserCommandWindow | BrowserCommandActiveTab | BrowserCommandStack },
    { "COMMAND_STACK_UNGROUP"sv, "Ungroup containing stack"sv, "Stacks"sv, "Remove the containing stack while keeping its children in place."sv, BrowserCommandWindow | BrowserCommandActiveTab | BrowserCommandStack },
    { "COMMAND_STACK_HIBERNATE_BACKGROUND"sv, "Hibernate stack background tabs"sv, "Stacks"sv, "Ask the native tab lifecycle to hibernate eligible background tabs in the containing stack."sv, BrowserCommandWindow | BrowserCommandActiveTab | BrowserCommandStack },
    { "COMMAND_OPEN_SETTINGS"sv, "Open settings"sv, "Browser"sv, "Open the browser settings page."sv, BrowserCommandWindow | BrowserCommandActiveTab },
    { "COMMAND_OPEN_CUSTOMIZATIONS"sv, "Open customizations"sv, "Browser"sv, "Open the installed script and style manager."sv, BrowserCommandWindow | BrowserCommandActiveTab },
    { "COMMAND_OPEN_DOWNLOADS"sv, "Open downloads"sv, "Browser"sv, "Open the downloads page."sv, BrowserCommandWindow | BrowserCommandActiveTab },
    { "COMMAND_OPEN_ABOUT"sv, "Open about page"sv, "Browser"sv, "Open the browser about page."sv, BrowserCommandWindow | BrowserCommandActiveTab },
    { "COMMAND_TOGGLE_MENU_BAR"sv, "Toggle menu bar"sv, "Browser"sv, "Show or hide the native menu bar."sv, BrowserCommandWindow | BrowserCommandActiveTab },
    { "COMMAND_OPEN_HISTORY"sv, "Open history"sv, "Browser"sv, "Open the browsing history page."sv, BrowserCommandWindow | BrowserCommandActiveTab },
    { "COMMAND_TOGGLE_BOOKMARKS_BAR"sv, "Toggle bookmarks bar"sv, "Browser"sv, "Show or hide the bookmarks bar."sv, BrowserCommandWindow | BrowserCommandActiveTab },
    { "COMMAND_TOGGLE_SIDEBAR"sv, "Toggle sidebar"sv, "Browser"sv, "Show or hide the tab sidebar when available."sv, BrowserCommandWindow | BrowserCommandActiveTab },
    { "COMMAND_TOGGLE_FULLSCREEN"sv, "Toggle full screen"sv, "Window"sv, "Enter or leave full-screen mode for this window."sv, BrowserCommandWindow | BrowserCommandActiveTab },
};

ReadonlySpan<BrowserCommandDescriptor const> browser_command_catalog()
{
    return commands;
}

Optional<BrowserCommandDescriptor const&> browser_command_by_id(StringView id)
{
    for (auto const& command : commands) {
        if (command.id == id)
            return command;
    }
    return {};
}

}
