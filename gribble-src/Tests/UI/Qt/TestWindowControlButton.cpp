/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibTest/TestCase.h>
#include <UI/Qt/ChromeLayout.h>
#include <UI/Qt/Theme.h>
#include <UI/Qt/WindowControlButton.h>

#include <QApplication>
#include <QBoxLayout>
#include <QImage>

TEST_CASE(window_control_face_is_rectangular_and_roundness_does_not_change_hit_targets)
{
    for (bool inset : { false, true }) {
        Ladybird::WindowControlButton button(Ladybird::ControlButton::Close, "Close", { 16, 16 }, { 38, 34 });
        button.set_round(inset);
        button.show();
        QApplication::processEvents();

        auto hit_size = button.size();
        QImage image(hit_size, QImage::Format_ARGB32_Premultiplied);
        auto render = [&](int roundness) {
            image.fill(Qt::transparent);
            Ladybird::Theme::set_chrome_roundness(roundness);
            button.render(&image);
            EXPECT(button.size() == hit_size);
        };

        render(0);
        auto mac_style = Ladybird::uses_macos_titlebar();
        auto top = (image.height() - (mac_style ? 14 : 22)) / 2;
        auto left = mac_style ? (image.width() - 14) / 2 + 1 : 3;
        auto square_corner = image.pixelColor(left, top + 1);
        auto face_center_top = image.pixelColor(image.width() / 2, top + 1);
        auto face_interior = image.pixelColor(image.width() / 2, image.height() / 2 + 4);
        EXPECT_EQ(square_corner, face_center_top);
        EXPECT_NE(face_center_top, image.pixelColor(image.width() / 2, top - 1));

        for (auto roundness : { 25, 50, 75, 100 }) {
            render(roundness);
            EXPECT_EQ(image.pixelColor(image.width() / 2, image.height() / 2 + 4), face_interior);
            if (roundness >= 50)
                EXPECT_NE(image.pixelColor(left, top + 1), square_corner);
        }
    }

    Ladybird::Theme::set_chrome_roundness(50);
}

TEST_CASE(desktop_close_uses_the_same_box_fill_as_other_window_controls)
{
    if constexpr (Ladybird::uses_macos_titlebar())
        return;

    auto face_fill = [](Ladybird::ControlButton type) {
        Ladybird::WindowControlButton button(type, "Control", { 16, 16 }, { 38, 34 });
        QImage image(button.size(), QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::transparent);
        button.render(&image);
        return image.pixelColor(image.width() / 2, 9);
    };

    EXPECT_EQ(face_fill(Ladybird::ControlButton::Close), face_fill(Ladybird::ControlButton::Minimize));
}

TEST_CASE(window_control_reordering_keeps_distinct_buttons_in_platform_order)
{
    QWidget window;
    auto buttons = Ladybird::create_window_control_buttons(window, "TestWindowControls", { 16, 16 }, { 38, 34 });
    auto* layout = static_cast<QBoxLayout*>(buttons.container->layout());
    for (bool on_left : { false, true, false }) {
        Ladybird::set_window_control_button_order(*buttons.container, on_left);
        for (auto* button : { buttons.minimize, buttons.maximize, buttons.close }) {
            if (!button->isHidden())
                EXPECT(layout->indexOf(button) >= 0);
        }
        if constexpr (Ladybird::uses_macos_titlebar()) {
            ASSERT(layout->count() == 3);
            EXPECT_EQ(layout->itemAt(0)->widget(), on_left ? buttons.close : buttons.minimize);
            EXPECT_EQ(layout->itemAt(1)->widget(), on_left ? buttons.minimize : buttons.maximize);
            EXPECT_EQ(layout->itemAt(2)->widget(), on_left ? buttons.maximize : buttons.close);
        }
    }
}
