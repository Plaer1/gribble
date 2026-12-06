/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Optional.h>
#include <LibGfx/Forward.h>
#include <LibWebCommon/PixelUnits.h>
#include <cmath>
#include <limits>

namespace Web::ScreenshotCaptureLimits {

constexpr u64 maximum_pixel_count = 32'000'000;
constexpr u64 bytes_per_pixel = 4;
constexpr u64 maximum_bytes = 128 * 1024 * 1024;
constexpr int maximum_bitmap_dimension = 65'535;

constexpr bool is_within_budget(u64 width, u64 height)
{
    if (width == 0 || height == 0 || width > maximum_bitmap_dimension || height > maximum_bitmap_dimension)
        return false;
    return width <= maximum_pixel_count / height && width * height <= maximum_pixel_count
        && width * height <= maximum_bytes / bytes_per_pixel;
}

// Prepare the integer rectangle used by capture without first narrowing floating point device
// coordinates into ints. Keep the existing enclosing-device-rect rounding rules: floor the origin,
// ceil the size.
inline Optional<Gfx::IntRect> checked_capture_rect(CSSPixelRect const& css_rect, double scale)
{
    if (!std::isfinite(scale) || scale <= 0)
        return {};

    auto x = css_rect.x().to_double() * scale;
    auto y = css_rect.y().to_double() * scale;
    auto width = css_rect.width().to_double() * scale;
    auto height = css_rect.height().to_double() * scale;
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(width) || !std::isfinite(height))
        return {};

    auto left = std::floor(x);
    auto top = std::floor(y);
    auto rounded_width = std::ceil(width);
    auto rounded_height = std::ceil(height);
    auto int_min = static_cast<double>(std::numeric_limits<int>::min());
    auto int_max = static_cast<double>(std::numeric_limits<int>::max());
    if (left < int_min || left > int_max || top < int_min || top > int_max
        || rounded_width <= 0 || rounded_width > int_max || rounded_height <= 0 || rounded_height > int_max)
        return {};

    auto integer_width = static_cast<int>(rounded_width);
    auto integer_height = static_cast<int>(rounded_height);
    if (!is_within_budget(static_cast<u64>(integer_width), static_cast<u64>(integer_height)))
        return {};

    auto right = static_cast<i64>(left) + integer_width;
    auto bottom = static_cast<i64>(top) + integer_height;
    if (right > std::numeric_limits<int>::max() || bottom > std::numeric_limits<int>::max())
        return {};

    return Gfx::IntRect { static_cast<int>(left), static_cast<int>(top), integer_width, integer_height };
}

}
