/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Optional.h>
#include <LibTest/TestCase.h>
#include <UI/Qt/ScreenshotSelectionOverlay.h>
#include <UI/Qt/SystemAppearance.h>

#include <QApplication>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPushButton>

using Ladybird::ScreenshotSelectionOverlay;

static QImage create_frame()
{
    QImage frame(400, 200, QImage::Format_RGB32);
    frame.fill(Qt::white);
    for (int y = 20; y < 60; ++y) {
        for (int x = 40; x < 140; ++x)
            frame.setPixel(x, y, qRgb(255, 0, 0));
    }
    return frame;
}

static void send_mouse(QWidget& widget, QEvent::Type type, QPoint position)
{
    auto buttons = type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton;
    auto button = type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton;
    QMouseEvent event(type, position, widget.mapToGlobal(position), button, buttons, Qt::NoModifier);
    QApplication::sendEvent(&widget, &event);
}

static void send_key(QWidget& widget, Qt::Key key)
{
    QKeyEvent event(QEvent::KeyPress, key, Qt::NoModifier);
    QApplication::sendEvent(&widget, &event);
}

struct Result {
    Optional<QImage> image;
    bool closed { false };
};

static void track(ScreenshotSelectionOverlay& overlay, Result& result)
{
    result = {};
    overlay.on_finished = [&result](QImage image) { result.image = image; };
    overlay.on_close = [&result] { result.closed = true; };
}

TEST_CASE(a_selection_crops_the_frame_in_its_own_pixels)
{
    QWidget view;
    view.resize(200, 100);
    ScreenshotSelectionOverlay overlay { create_frame(), &view };
    Result result;
    track(overlay, result);
    view.show();

    overlay.select(QRect(20, 10, 50, 20));
    EXPECT(result.image.has_value());
    EXPECT_EQ(result.image->size(), QSize(100, 40));
    EXPECT_EQ(result.image->pixel(0, 0), qRgb(255, 0, 0));
    EXPECT_EQ(result.image->pixel(99, 39), qRgb(255, 0, 0));
    EXPECT(!overlay.isVisible());
}

TEST_CASE(a_selection_is_bounded_by_the_frame)
{
    QWidget view;
    view.resize(200, 100);
    ScreenshotSelectionOverlay overlay { create_frame(), &view };
    Result result;
    track(overlay, result);
    view.show();

    overlay.select(QRect(150, 50, 100, 100));
    EXPECT(result.image.has_value());
    EXPECT_EQ(result.image->size(), QSize(100, 100));
}

TEST_CASE(a_click_without_a_drag_selects_nothing)
{
    QWidget view;
    view.resize(200, 100);
    ScreenshotSelectionOverlay overlay { create_frame(), &view };
    Result result;
    track(overlay, result);
    view.show();

    send_mouse(overlay, QEvent::MouseButtonPress, QPoint(100, 80));
    send_mouse(overlay, QEvent::MouseButtonRelease, QPoint(100, 80));
    EXPECT(!result.image.has_value());
    EXPECT(overlay.isVisible());

    send_mouse(overlay, QEvent::MouseButtonPress, QPoint(10, 70));
    send_mouse(overlay, QEvent::MouseMove, QPoint(60, 90));
    send_mouse(overlay, QEvent::MouseButtonRelease, QPoint(60, 90));
    EXPECT(result.image.has_value());
    EXPECT_EQ(result.image->size(), QSize(100, 40));
}

TEST_CASE(buddy_tracks_the_pointer_and_stays_out_of_the_capture)
{
    QWidget view;
    view.resize(660, 600);
    auto page = create_frame();
    ScreenshotSelectionOverlay overlay { page, &view, ScreenshotSelectionOverlay::Purpose::SaveScreenshot };
    Result result;
    track(overlay, result);
    view.show();

    auto render_center = [&] {
        QImage rendered(overlay.size(), QImage::Format_RGB32);
        overlay.render(&rendered);
        return rendered.copy(QRect(310, 280, 40, 45));
    };
    send_mouse(overlay, QEvent::MouseMove, QPoint(40, 275));
    auto looking_left = render_center();
    send_mouse(overlay, QEvent::MouseMove, QPoint(620, 275));
    auto looking_right = render_center();
    EXPECT(looking_left != looking_right);

    auto previous_reduced_motion = Ladybird::SystemAppearance::user_prefers_reduced_motion();
    Ladybird::SystemAppearance::set_user_prefers_reduced_motion(true);
    send_mouse(overlay, QEvent::MouseMove, QPoint(40, 370));
    auto resting = render_center();
    send_mouse(overlay, QEvent::MouseMove, QPoint(620, 370));
    EXPECT(resting == render_center());
    Ladybird::SystemAppearance::set_user_prefers_reduced_motion(previous_reduced_motion);

    send_mouse(overlay, QEvent::MouseButtonPress, QPoint(40, 275));
    auto selecting = render_center();
    EXPECT(selecting != resting);
    EXPECT(qAbs(qRed(selecting.pixel(1, 1)) - qRed(selecting.pixel(20, 30))) <= 2);

    overlay.use_whole_frame();
    EXPECT(result.image.has_value());
    EXPECT(result.image.value() == page);
}

TEST_CASE(selection_stays_open_until_saved_in_the_chosen_format)
{
    using Format = ScreenshotSelectionOverlay::Format;
    for (auto format : { Format::PNG, Format::JPEG, Format::SVG, Format::MHTML }) {
        QWidget view;
        view.resize(660, 600);
        ScreenshotSelectionOverlay overlay { create_frame(), &view, ScreenshotSelectionOverlay::Purpose::SaveScreenshot };
        auto* save = overlay.findChild<QPushButton*>("ScreenshotSelectionSaveButton");
        Optional<Format> saved_format;
        overlay.on_raster_requested = [&](QImage image, Format format) {
            saved_format = format;
            EXPECT_EQ(image.size(), QSize(60, 33));
        };
        overlay.on_vector_requested = [&](Format format, bool full_page, Optional<QRect> region, QSize size, Vector<QRect>) {
            saved_format = format;
            EXPECT(!full_page);
            EXPECT(region.has_value());
            EXPECT_EQ(region.value(), QRect(61, 110, 60, 33));
            EXPECT_EQ(size, QSize(400, 200));
        };
        view.show();
        EXPECT(!save->isVisible());
        send_mouse(overlay, QEvent::MouseButtonPress, QPoint(100, 330));
        send_mouse(overlay, QEvent::MouseMove, QPoint(200, 430));
        send_mouse(overlay, QEvent::MouseButtonRelease, QPoint(200, 430));
        EXPECT(overlay.isVisible());
        EXPECT(save->isVisible());
        EXPECT(!saved_format.has_value());

        if (format == Format::JPEG)
            overlay.findChild<QPushButton*>("ScreenshotSelectionFormatJPEGButton")->click();
        if (format == Format::SVG)
            overlay.findChild<QPushButton*>("ScreenshotSelectionFormatSVGButton")->click();
        if (format == Format::MHTML)
            overlay.findChild<QPushButton*>("ScreenshotSelectionFormatMHTMLButton")->click();
        save->click();
        EXPECT(saved_format == format);
        EXPECT(!overlay.isVisible());
    }
}

TEST_CASE(element_selection_leaves_gaps_out_of_the_capture)
{
    using Format = ScreenshotSelectionOverlay::Format;
    for (auto format : { Format::PNG, Format::JPEG, Format::SVG, Format::MHTML }) {
        QWidget view;
        view.resize(400, 200);
        ScreenshotSelectionOverlay overlay { create_frame(), &view, ScreenshotSelectionOverlay::Purpose::SaveScreenshot };
        view.show();
        auto* save = overlay.findChild<QPushButton*>("ScreenshotSelectionSaveButton");
        overlay.findChild<QPushButton*>("ScreenshotElementsModeButton")->click();

        auto left = QRect(10, 150, 30, 20);
        auto right = QRect(100, 150, 30, 20);
        overlay.toggle_selected_element(1, left);
        overlay.toggle_selected_element(2, QRect(70, 150, 15, 20));
        overlay.toggle_selected_element(2, QRect(70, 150, 15, 20));
        overlay.toggle_selected_element(3, right);
        EXPECT(save->isVisible());

        bool captured = false;
        overlay.on_raster_requested = [&](QImage image, Format actual) {
            captured = true;
            EXPECT(actual == format);
            EXPECT_EQ(image.size(), QSize(120, 20));
            EXPECT_EQ(image.pixelColor(5, 5).alpha(), 255);
            EXPECT_EQ(image.pixelColor(100, 5).alpha(), 255);
            EXPECT_EQ(image.pixelColor(65, 5), format == Format::JPEG ? QColor(Qt::white) : QColor(Qt::transparent));
        };
        overlay.on_vector_requested = [&](Format actual, bool full_page, Optional<QRect> region, QSize, Vector<QRect> clip) {
            captured = true;
            EXPECT(actual == format);
            EXPECT(!full_page);
            EXPECT_EQ(region.value(), QRect(10, 150, 120, 20));
            EXPECT((clip == Vector<QRect> { left, right }));
        };

        if (format == Format::JPEG)
            overlay.findChild<QPushButton*>("ScreenshotSelectionFormatJPEGButton")->click();
        if (format == Format::SVG)
            overlay.findChild<QPushButton*>("ScreenshotSelectionFormatSVGButton")->click();
        if (format == Format::MHTML)
            overlay.findChild<QPushButton*>("ScreenshotSelectionFormatMHTMLButton")->click();
        save->click();
        EXPECT(captured);
    }
}

TEST_CASE(the_keyboard_takes_the_whole_frame_or_cancels)
{
    QWidget view;
    view.resize(200, 100);
    Result result;

    {
        ScreenshotSelectionOverlay overlay { create_frame(), &view };
        track(overlay, result);
        view.show();
        send_key(overlay, Qt::Key_Return);
        EXPECT(result.image.has_value());
        EXPECT_EQ(result.image->size(), QSize(400, 200));
    }

    {
        ScreenshotSelectionOverlay overlay { create_frame(), &view };
        track(overlay, result);
        send_key(overlay, Qt::Key_Escape);
        EXPECT(!result.image.has_value());
        EXPECT(result.closed);
        EXPECT(!overlay.isVisible());
    }
}

TEST_CASE(the_instructions_keep_their_padding_when_their_buttons_grow)
{
    QWidget view;
    view.resize(1000, 400);
    ScreenshotSelectionOverlay overlay { create_frame(), &view };
    view.show();

    auto* instructions = overlay.findChild<QWidget*>("ScreenshotSelectionInstructions");
    auto buttons = instructions->findChildren<QPushButton*>();
    for (auto* button : buttons) {
        auto font = button->font();
        font.setPointSizeF(font.pointSizeF() * 2);
        button->setFont(font);
    }
    QApplication::processEvents();

    for (auto* button : buttons) {
        EXPECT(button->geometry().top() >= 8);
        EXPECT(instructions->height() - button->geometry().bottom() - 1 >= 8);
    }
}

TEST_CASE(the_keyboard_reaches_every_choice)
{
    QWidget view;
    view.resize(1000, 300);
    Result result;
    auto press = [](Qt::Key key) { send_key(*QApplication::focusWidget(), key); };

    {
        ScreenshotSelectionOverlay overlay { create_frame(), &view };
        track(overlay, result);
        view.show();
        view.activateWindow();
        overlay.setFocus();
        QApplication::processEvents();

        press(Qt::Key_Tab);
        EXPECT_EQ(QApplication::focusWidget(), overlay.findChild<QPushButton*>("ScreenshotSelectionWholeFrameButton"));
        press(Qt::Key_Tab);
        EXPECT_EQ(QApplication::focusWidget(), overlay.findChild<QPushButton*>("ScreenshotSelectionSkipButton"));
        press(Qt::Key_Return);
        EXPECT(result.image.has_value());
        EXPECT(result.image->isNull());
    }

    {
        ScreenshotSelectionOverlay overlay { create_frame(), &view };
        track(overlay, result);
        overlay.show();
        overlay.setFocus();
        QApplication::processEvents();

        // Tab stays within the overlay, going around from the last button back to the selection.
        press(Qt::Key_Backtab);
        EXPECT_EQ(QApplication::focusWidget(), overlay.findChild<QPushButton*>("ScreenshotSelectionCancelButton"));
        press(Qt::Key_Tab);
        EXPECT_EQ(QApplication::focusWidget(), &overlay);
        press(Qt::Key_Return);
        EXPECT_EQ(result.image->size(), QSize(400, 200));
    }
}

TEST_CASE(the_instructions_offer_the_same_choices)
{
    QWidget view;
    view.resize(400, 300);
    Result result;

    ScreenshotSelectionOverlay overlay { create_frame(), &view };
    track(overlay, result);
    view.show();
    overlay.findChild<QPushButton*>("ScreenshotSelectionWholeFrameButton")->click();
    EXPECT_EQ(result.image->size(), QSize(400, 200));

    ScreenshotSelectionOverlay second_overlay { create_frame(), &view };
    track(second_overlay, result);
    second_overlay.findChild<QPushButton*>("ScreenshotSelectionSkipButton")->click();
    EXPECT(result.image->isNull());

    ScreenshotSelectionOverlay third_overlay { create_frame(), &view };
    track(third_overlay, result);
    third_overlay.findChild<QPushButton*>("ScreenshotSelectionCancelButton")->click();
    EXPECT(!result.image.has_value());
    EXPECT(result.closed);
}

TEST_CASE(save_screenshot_format_toggle_defaults_to_png_and_switches_to_svg)
{
    QWidget view;
    view.resize(400, 300);

    // ReportIssue does not show a format toggle.
    {
        ScreenshotSelectionOverlay overlay { create_frame(), &view, ScreenshotSelectionOverlay::Purpose::ReportIssue };
        EXPECT_EQ(overlay.findChild<QPushButton*>("ScreenshotSelectionFormatPNGButton"), nullptr);
        EXPECT_EQ(overlay.findChild<QPushButton*>("ScreenshotSelectionFormatSVGButton"), nullptr);
    }

    // SaveScreenshot defaults to PNG.
    {
        ScreenshotSelectionOverlay overlay { create_frame(), &view, ScreenshotSelectionOverlay::Purpose::SaveScreenshot };
        auto* png_button = overlay.findChild<QPushButton*>("ScreenshotSelectionFormatPNGButton");
        auto* svg_button = overlay.findChild<QPushButton*>("ScreenshotSelectionFormatSVGButton");
        EXPECT(png_button != nullptr);
        EXPECT(svg_button != nullptr);
        EXPECT(png_button->isChecked());
        EXPECT(!svg_button->isChecked());
        EXPECT_EQ(overlay.format(), ScreenshotSelectionOverlay::Format::PNG);

        bool png_full_page = false;
        bool svg_requested = false;
        overlay.on_full_page_requested = [&](ScreenshotSelectionOverlay::Format) { png_full_page = true; };
        overlay.on_vector_requested = [&](ScreenshotSelectionOverlay::Format, bool, Optional<QRect>, QSize, Vector<QRect>) { svg_requested = true; };
        overlay.findChild<QPushButton*>("ScreenshotFullPageModeButton")->click();
        EXPECT(png_full_page);
        EXPECT(!svg_requested);
    }

    // Toggling to SVG routes area selection, visible page, and full page to on_vector_requested.
    {
        ScreenshotSelectionOverlay overlay { create_frame(), &view, ScreenshotSelectionOverlay::Purpose::SaveScreenshot };
        view.show();
        auto* png_button = overlay.findChild<QPushButton*>("ScreenshotSelectionFormatPNGButton");
        auto* svg_button = overlay.findChild<QPushButton*>("ScreenshotSelectionFormatSVGButton");
        svg_button->click();
        EXPECT(!png_button->isChecked());
        EXPECT(svg_button->isChecked());
        EXPECT_EQ(overlay.format(), ScreenshotSelectionOverlay::Format::SVG);
        EXPECT(!overlay.findChild<QPushButton*>("ScreenshotElementModeButton")->isEnabled());

        Optional<QImage> png_image;
        bool svg_called = false;
        bool svg_full_page = true;
        Optional<QRect> svg_area;
        QSize svg_frame_size;
        overlay.on_finished = [&](QImage image) { png_image = image; };
        overlay.on_vector_requested = [&](ScreenshotSelectionOverlay::Format, bool full_page, Optional<QRect> area, QSize frame_size, Vector<QRect>) {
            svg_called = true;
            svg_full_page = full_page;
            svg_area = area;
            svg_frame_size = frame_size;
        };
        overlay.select(QRect(40, 30, 100, 60));
        EXPECT(!png_image.has_value());
        EXPECT(svg_called);
        EXPECT(!svg_full_page);
        EXPECT(svg_area.has_value());
        EXPECT_EQ(*svg_area, QRect(40, 20, 100, 40));
        EXPECT_EQ(svg_frame_size, QSize(400, 200));
    }

    {
        ScreenshotSelectionOverlay overlay { create_frame(), &view, ScreenshotSelectionOverlay::Purpose::SaveScreenshot };
        overlay.findChild<QPushButton*>("ScreenshotSelectionFormatSVGButton")->click();

        Optional<QImage> png_image;
        bool svg_called = false;
        bool svg_full_page = true;
        Optional<QRect> svg_area { QRect(1, 2, 3, 4) };
        overlay.on_finished = [&](QImage image) { png_image = image; };
        overlay.on_vector_requested = [&](ScreenshotSelectionOverlay::Format, bool full_page, Optional<QRect> area, QSize, Vector<QRect>) {
            svg_called = true;
            svg_full_page = full_page;
            svg_area = area;
        };
        overlay.findChild<QPushButton*>("ScreenshotSelectionWholeFrameButton")->click();
        EXPECT(!png_image.has_value());
        EXPECT(svg_called);
        EXPECT(!svg_full_page);
        EXPECT(!svg_area.has_value());
    }

    {
        ScreenshotSelectionOverlay overlay { create_frame(), &view, ScreenshotSelectionOverlay::Purpose::SaveScreenshot };
        overlay.findChild<QPushButton*>("ScreenshotSelectionFormatSVGButton")->click();

        bool png_full_page = false;
        bool svg_called = false;
        bool svg_full_page = false;
        Optional<QRect> svg_area { QRect(1, 2, 3, 4) };
        overlay.on_full_page_requested = [&](ScreenshotSelectionOverlay::Format) { png_full_page = true; };
        overlay.on_vector_requested = [&](ScreenshotSelectionOverlay::Format, bool full_page, Optional<QRect> area, QSize, Vector<QRect>) {
            svg_called = true;
            svg_full_page = full_page;
            svg_area = area;
        };
        overlay.findChild<QPushButton*>("ScreenshotFullPageModeButton")->click();
        EXPECT(!png_full_page);
        EXPECT(svg_called);
        EXPECT(svg_full_page);
        EXPECT(!svg_area.has_value());
    }
}
