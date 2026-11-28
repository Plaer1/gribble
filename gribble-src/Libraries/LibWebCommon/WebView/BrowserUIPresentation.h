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

enum class BrowserUITheme : u8 {
    Default,
    OpenClank,
};

// A validated browser presentation value. It is data only; renderer callers must still verify native page ownership
// before applying it to document styling.
struct BrowserUIPresentation {
    Optional<String> font_family;
    Optional<u8> font_size;
    BrowserUIDensity density { BrowserUIDensity::Regular };
    bool compact_tab_titles { false };
    BrowserUITheme theme { BrowserUITheme::Default };
    Optional<String> browser_background_json;
    u8 chrome_roundness { 50 };
    bool low_motion { false };

    bool operator==(BrowserUIPresentation const&) const = default;
};

}
