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

#include <UI/Qt/OpenClankAccents.h>
#include <QDir>
#include <QFile>
#include <QIcon>
#include <QTemporaryDir>
#include <QWidget>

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

using Ladybird::ControlButton;
using Ladybird::WindowControlButton;

static constexpr QSize ICON_SIZE { 16, 16 };
static constexpr QSize BUTTON_SIZE { 38, 38 };

// An icon theme whose icons each fill one quarter of their canvas with green, which no button is drawn in.
class TestIconTheme {
public:
    explicit TestIconTheme(QStringList const& icons)
        : m_previous_search_paths(QIcon::themeSearchPaths())
        , m_previous_name(QIcon::themeName())
        , m_previous_fallback_name(QIcon::fallbackThemeName())
    {
        QDir directory(m_directory.path());
        EXPECT(directory.mkpath("Test/16x16/actions"));
        QFile index(directory.filePath("Test/index.theme"));
        EXPECT(index.open(QIODevice::WriteOnly));
        index.write("[Icon Theme]\nName=Test\nDirectories=16x16/actions\n[16x16/actions]\nSize=16\nType=Fixed\n");
        index.close();

        for (qsizetype i = 0; i < icons.size(); ++i) {
            QImage image(ICON_SIZE, QImage::Format_ARGB32_Premultiplied);
            image.fill(Qt::transparent);
            for (int y = 0; y < 8; ++y) {
                for (int x = 0; x < 8; ++x)
                    image.setPixelColor(x + (i % 2) * 8, y + (i / 2) * 8, Qt::green);
            }
            EXPECT(image.save(directory.filePath(QString("Test/16x16/actions/%1.png").arg(icons[i]))));
        }

        QIcon::setThemeSearchPaths({ m_directory.path() });
        QIcon::setFallbackThemeName({});
        QIcon::setThemeName("Test");
    }

    ~TestIconTheme()
    {
        QIcon::setThemeSearchPaths(m_previous_search_paths);
        QIcon::setFallbackThemeName(m_previous_fallback_name);
        QIcon::setThemeName(m_previous_name);
    }

private:
    QTemporaryDir m_directory;
    QStringList m_previous_search_paths;
    QString m_previous_name;
    QString m_previous_fallback_name;
};

static QImage draw_button(ControlButton type, bool is_maximized = false)
{
    QWidget window;
    window.resize(200, 100);
    WindowControlButton button(type, {}, ICON_SIZE, BUTTON_SIZE, &window);
    button.set_round(true);
    if (is_maximized)
        window.setWindowState(Qt::WindowMaximized);
    return button.grab().toImage();
}

static bool has_green_pixel(QImage const& image)
{
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            auto color = image.pixelColor(x, y);
            if (color.green() > color.red() + 64 && color.green() > color.blue() + 64)
                return true;
        }
    }
    return false;
}

TEST_CASE(round_buttons_show_the_icons_of_the_icon_theme_in_their_own_color)
{
    if constexpr (Ladybird::uses_macos_titlebar())
        return;
    auto own_minimize = draw_button(ControlButton::Minimize);
    auto own_close = draw_button(ControlButton::Close);

    TestIconTheme theme({ "window-minimize-symbolic", "window-maximize-symbolic", "window-restore-symbolic", "window-close-symbolic" });
    auto minimize = draw_button(ControlButton::Minimize);
    auto maximize = draw_button(ControlButton::Maximize);
    auto restore = draw_button(ControlButton::Maximize, true);
    auto close = draw_button(ControlButton::Close);

    EXPECT(minimize != own_minimize);
    EXPECT(close != own_close);
    EXPECT(minimize != maximize);
    EXPECT(maximize != restore);
    EXPECT(restore != close);
    for (auto const& image : { minimize, maximize, restore, close })
        EXPECT(!has_green_pixel(image));

    // The first icon fills the top left quarter of its canvas, which is in the middle of the circle at the button's end.
    auto device_pixel_ratio = minimize.devicePixelRatio();
    auto pixel = [&](int x, int y) { return minimize.pixelColor(static_cast<int>(x * device_pixel_ratio), static_cast<int>(y * device_pixel_ratio)); };
    EXPECT_EQ(pixel(12, 13), QColor::fromRgb(Ladybird::open_clank_accents[1]));
    EXPECT(pixel(12, 13) != pixel(24, 25));
    EXPECT_EQ(pixel(24, 13), pixel(24, 25));
    EXPECT_EQ(pixel(12, 25), pixel(24, 25));
}

TEST_CASE(round_buttons_keep_their_own_glyphs_unless_the_icon_theme_has_every_icon)
{
    if constexpr (Ladybird::uses_macos_titlebar())
        return;
    auto own_minimize = draw_button(ControlButton::Minimize);
    auto own_close = draw_button(ControlButton::Close);

    // Qt would show the full-color close icon in place of the symbolic one.
    TestIconTheme theme({ "window-minimize-symbolic", "window-maximize-symbolic", "window-restore-symbolic", "window-close" });
    EXPECT_EQ(draw_button(ControlButton::Minimize), own_minimize);
    EXPECT_EQ(draw_button(ControlButton::Close), own_close);
}

TEST_CASE(the_maximize_button_of_a_maximized_window_offers_to_restore_it)
{
    if constexpr (Ladybird::uses_macos_titlebar())
        return;
    TestIconTheme theme({});
    EXPECT(draw_button(ControlButton::Maximize) != draw_button(ControlButton::Maximize, true));
}
