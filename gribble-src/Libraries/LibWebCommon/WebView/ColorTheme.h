/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <LibWebCommon/WebView/BrowserUIPresentation.h>

namespace WebView {

// Open Clank static/js/theme/tokens.js. Android reads these rows in chrome.mjs.
struct ThemePreset {
    bool dark;
    u32 page;
    u32 text;
    u32 panel;
    u32 border;
    u32 accent;
    // Text and link colors adjusted for small controls on both page and panel.
    u32 ink;
    u32 link;
    StringView pattern;
    u32 effect;
    double intensity;
};

inline constexpr Optional<ThemePreset> theme_preset(ColorTheme theme)
{
    switch (theme) {
    case ColorTheme::Dark:
        return ThemePreset { true, 0x282c34, 0x9cdef2, 0x111111, 0x355a66, 0xe06c75, 0x9cdef2, 0xe2737c, "none"sv, 0x9cdef2, 1 };
    case ColorTheme::Light:
        return ThemePreset { false, 0xf0ebe3, 0x5a5248, 0xfaf6f0, 0xd4cdc2, 0xc47d5a, 0x5a5248, 0x8f5b42, "dots"sv, 0x5a5248, 1 };
    case ColorTheme::Midnight:
        return ThemePreset { true, 0x0d1117, 0xc9d1d9, 0x161b22, 0x30363d, 0xf85149, 0xc9d1d9, 0xf85149, "rain"sv, 0xffffff, 0.5 };
    case ColorTheme::Paper:
        return ThemePreset { false, 0xfaf8f5, 0x3b3836, 0xffffff, 0xd5d0c8, 0xc5ac4a, 0x3b3836, 0x7e6e2f, "dots"sv, 0x3b3836, 1 };
    case ColorTheme::Cyberpunk:
        return ThemePreset { true, 0x0a0a0f, 0x0ff0fc, 0x12101a, 0x9b30ff, 0xe040fb, 0x0ff0fc, 0xe040fb, "synapse"sv, 0x0ff0fc, 1 };
    case ColorTheme::Retrowave:
        return ThemePreset { true, 0x1a1a2e, 0xe94560, 0x16213e, 0x533483, 0xe94560, 0xeb5870, 0xeb5870, "embers"sv, 0xe94560, 1 };
    case ColorTheme::Forest:
        return ThemePreset { true, 0x1b2a1b, 0xa8d5a2, 0x142414, 0x3d6b3d, 0x7cb871, 0xa8d5a2, 0x7cb871, "petals"sv, 0xa8d5a2, 1 };
    case ColorTheme::Ocean:
        return ThemePreset { true, 0x0b1a2c, 0x64d2ff, 0x091422, 0x1e5074, 0x4facfe, 0x64d2ff, 0x4facfe, "constellations"sv, 0x64d2ff, 1 };
    case ColorTheme::Ume:
        return ThemePreset { true, 0x2b1b2e, 0xf5c2e7, 0x1e1420, 0x6c4675, 0xf5a0c0, 0xf5c2e7, 0xf5a0c0, "petals"sv, 0xf5a0c0, 1 };
    case ColorTheme::Copper:
        return ThemePreset { true, 0x1c1410, 0xe8c39e, 0x140f0a, 0x7a5533, 0xd4764e, 0xe8c39e, 0xd4764e, "none"sv, 0xe8c39e, 1 };
    case ColorTheme::Terminal:
        return ThemePreset { true, 0x000000, 0x00ff41, 0x0a0a0a, 0x003b00, 0x00ff41, 0x00ff41, 0x00ff41, "perlin-flow"sv, 0x00ff41, 0.8 };
    case ColorTheme::Organs:
        return ThemePreset { true, 0x0a0406, 0xefe1c8, 0x15080a, 0x3a1519, 0xc83240, 0xefe1c8, 0xd0515d, "rain"sv, 0x451616, 0.65 };
    case ColorTheme::Lavender:
        return ThemePreset { false, 0xf3eef8, 0x3d3551, 0xfaf7ff, 0xcec3de, 0x9b6dcc, 0x3d3551, 0x7f59a7, "none"sv, 0x3d3551, 1 };
    case ColorTheme::Gpt:
        return ThemePreset { true, 0x212121, 0xececec, 0x171717, 0x424242, 0x949494, 0xececec, 0x949494, "none"sv, 0xececec, 1 };
    case ColorTheme::Claude:
        return ThemePreset { true, 0x262624, 0xf5f4f0, 0x30302e, 0x4a4a47, 0xc6613f, 0xf5f4f0, 0xd4876d, "none"sv, 0xf5f4f0, 1 };
    case ColorTheme::Cute:
        return ThemePreset { false, 0xfff0f5, 0xd4608a, 0xfff8fa, 0xf0c0d0, 0xff6b9d, 0xac4e70, 0xb04a6c, "sparkles"sv, 0xff8cb8, 1 };
    case ColorTheme::OpenClank:
    case ColorTheme::Neutral:
        return {};
    }
    VERIFY_NOT_REACHED();
}

}
