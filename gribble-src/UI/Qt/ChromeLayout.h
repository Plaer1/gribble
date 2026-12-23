/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Platform.h>

namespace Ladybird {

// The Ladybird button leaves this much room on either side of its tile for the tile's focus ring. Where the button is
// placed, the room on its leading side comes off the gap before it, so the tile stays put.
static constexpr int LADYBIRD_BUTTON_FOCUS_RING_ROOM = 3;
// The toolbar's contents start this far in from its leading edge.
static constexpr int TOOLBAR_HORIZONTAL_MARGIN = 8;
// Empty parts of a widget with this property move the window, and a double click on them maximizes it.
static constexpr auto WINDOW_DRAG_REGION_PROPERTY = "LadybirdWindowDragRegion";
// Empty parts of a widget with this property move the window through a handler other than the browser window's.
static constexpr auto MOVES_WINDOW_ON_PRESS_PROPERTY = "LadybirdMovesWindowOnPress";

static constexpr bool uses_macos_titlebar()
{
#if defined(AK_OS_MACOS)
    return true;
#else
    return false;
#endif
}

struct BrowserChromeLayoutPolicy {
    int expanded_sidebar_width;
    int collapsed_sidebar_width;
    int toolbar_height;
};

static constexpr BrowserChromeLayoutPolicy browser_chrome_layout_policy()
{
    return {
        .expanded_sidebar_width = 236,
        .collapsed_sidebar_width = 52,
        .toolbar_height = uses_macos_titlebar() ? 40 : 34,
    };
}

static constexpr bool show_menu_bar_option_available()
{
    return !uses_macos_titlebar();
}

}
