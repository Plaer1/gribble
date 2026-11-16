/*
 * Copyright (c) 2025, Aliaksandr Kalenik <kalenik.aliaksandr@gmail.com>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Optional.h>
#include <LibGfx/Color.h>
#include <LibGfx/Rect.h>

namespace Web::HTML {

// Chrome's shipped thresholds, matching ForceDarkSettings::default() on the Rust side; tests vary them through
// internals to isolate one role from the others.
inline constexpr i32 default_force_dark_foreground_threshold = 150;
inline constexpr i32 default_force_dark_background_threshold = 205;

struct NativeAppearancePaintTheme {
    u8 mode { 1 };
    float brightness { 100 };
    float contrast { 100 };
    float grayscale { 0 };
    float sepia { 0 };
    bool style_system_controls { true };
    Gfx::Color dark_background { 24, 26, 27 };
    Gfx::Color dark_text { 232, 230, 227 };
    Gfx::Color light_background { 220, 218, 215 };
    Gfx::Color light_text { 24, 26, 27 };

    bool operator==(NativeAppearancePaintTheme const&) const = default;
};

struct PaintConfig {
    bool paint_overlay { false };
    bool should_show_line_box_borders { false };
    bool should_show_caret_hit_test_debug_overlay { false };
    bool force_dark_enabled { false };
    i32 force_dark_foreground_threshold { default_force_dark_foreground_threshold };
    i32 force_dark_background_threshold { default_force_dark_background_threshold };
    Optional<NativeAppearancePaintTheme> native_appearance_theme {};
    Optional<Gfx::IntRect> canvas_fill_rect {};

    bool operator==(PaintConfig const& other) const = default;
};

}
