/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Optional.h>
#include <AK/String.h>
#include <AK/Types.h>

namespace WebView {

enum class BrowserUIDensity : u8 {
    Regular,
    Compact,
};

// Keep the wire and persisted names together. Neutral is a compatibility fallback.
#define ENUMERATE_COLOR_THEMES(X) \
    X(Neutral, "neutral") \
    X(Dark, "dark") \
    X(Light, "light") \
    X(Midnight, "midnight") \
    X(Paper, "paper") \
    X(Cyberpunk, "cyberpunk") \
    X(Retrowave, "retrowave") \
    X(Forest, "forest") \
    X(Ocean, "ocean") \
    X(Ume, "ume") \
    X(Copper, "copper") \
    X(Terminal, "terminal") \
    X(Organs, "organs") \
    X(Lavender, "lavender") \
    X(Gpt, "gpt") \
    X(Claude, "claude") \
    X(Cute, "cute") \
    X(OpenClank, "open-clank")

enum class ColorTheme : u8 {
#define __ENUMERATE_COLOR_THEME(name, string) name,
    ENUMERATE_COLOR_THEMES(__ENUMERATE_COLOR_THEME)
#undef __ENUMERATE_COLOR_THEME
};

// A validated browser presentation value. It is data only; renderer callers must still verify native page ownership
// before applying it to document styling.
struct BrowserUIPresentation {
    Optional<String> font_family;
    Optional<u8> font_size;
    BrowserUIDensity density { BrowserUIDensity::Regular };
    bool compact_tab_titles { false };
    ColorTheme theme { ColorTheme::Neutral };
    Optional<String> browser_background_json;
    u8 chrome_roundness { 50 };
    bool low_motion { false };

    bool operator==(BrowserUIPresentation const&) const = default;
};

}
