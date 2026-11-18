/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibTest/TestCase.h>
#include <UI/Qt/Theme.h>
#include <UI/Qt/WindowControlButton.h>

#include <QApplication>
#include <QImage>

TEST_CASE(gnome_window_control_shape_follows_chrome_roundness)
{
    Ladybird::WindowControlButton button(Ladybird::ControlButton::Close, "Close", { 16, 16 }, { 30, 30 });
    button.set_round(true);
    button.show();
    QApplication::processEvents();

    QImage image(button.size(), QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);

    Ladybird::Theme::set_chrome_roundness(0);
    button.render(&image);
    auto square_corner = image.pixelColor(7, 4);

    image.fill(Qt::transparent);
    Ladybird::Theme::set_chrome_roundness(50);
    button.render(&image);
    // QWidget renders an opaque backing surface, so compare the filled square corner with the untouched rounded corner.
    EXPECT_NE(image.pixelColor(7, 4), square_corner);

    Ladybird::Theme::set_chrome_roundness(50);
}
