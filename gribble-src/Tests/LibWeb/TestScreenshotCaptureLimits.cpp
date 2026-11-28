/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibTest/TestCase.h>
#include <LibWeb/Page/ScreenshotCaptureLimits.h>
#include <limits>

using namespace Web;

TEST_CASE(capture_pixel_budget_accepts_limit_and_rejects_wide_or_tall_overages)
{
    EXPECT(ScreenshotCaptureLimits::is_within_budget(4000, 8000));
    EXPECT(!ScreenshotCaptureLimits::is_within_budget(4001, 8000));
    EXPECT(ScreenshotCaptureLimits::is_within_budget(488, 65'535));
    EXPECT(!ScreenshotCaptureLimits::is_within_budget(489, 65'535));
    EXPECT(!ScreenshotCaptureLimits::is_within_budget(65'536, 1));
    EXPECT(!ScreenshotCaptureLimits::is_within_budget(0, 1));
}

TEST_CASE(capture_rect_checks_finiteness_positive_dimensions_and_int_conversion)
{
    auto normal_rect = ScreenshotCaptureLimits::checked_capture_rect({ CSSPixels(-2), CSSPixels(3), CSSPixels(20), CSSPixels(10) }, 1.5);
    ASSERT(normal_rect.has_value());
    EXPECT_EQ(normal_rect->x(), -3);
    EXPECT_EQ(normal_rect->y(), 4);
    EXPECT_EQ(normal_rect->width(), 30);
    EXPECT_EQ(normal_rect->height(), 15);

    EXPECT(!ScreenshotCaptureLimits::checked_capture_rect({ CSSPixels(0), CSSPixels(0), CSSPixels(0), CSSPixels(1) }, 1).has_value());
    EXPECT(!ScreenshotCaptureLimits::checked_capture_rect({ CSSPixels(0), CSSPixels(0), CSSPixels(1), CSSPixels(1) }, 0).has_value());
    EXPECT(!ScreenshotCaptureLimits::checked_capture_rect({ CSSPixels(0), CSSPixels(0), CSSPixels(1), CSSPixels(1) }, std::numeric_limits<double>::infinity()).has_value());
    EXPECT(!ScreenshotCaptureLimits::checked_capture_rect({ CSSPixels(0), CSSPixels(0), CSSPixels(1), CSSPixels(1) }, 3'000'000'000.0).has_value());
    EXPECT(!ScreenshotCaptureLimits::checked_capture_rect({ CSSPixels(2), CSSPixels(0), CSSPixels(1), CSSPixels(1) }, 1'500'000'000.0).has_value());
}
