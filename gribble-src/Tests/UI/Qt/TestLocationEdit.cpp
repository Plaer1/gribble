/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/JsonObject.h>
#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <UI/Qt/LocationEdit.h>

#include <QAction>
#include <QCoreApplication>
#include <QMouseEvent>
#include <QToolButton>
#include <QWidget>

namespace {

class EmptySuggestionProvider final : public WebView::OmniboxSuggestionProvider {
public:
    AK_ALLOC_WITH_KMALLOC;

    virtual void query(WebView::AutocompleteQueryID query_id, String, size_t) override
    {
        on_suggestions(query_id, {}, WebView::AutocompleteResultKind::Final);
    }

    virtual void cancel() override { }
};

}

TEST_CASE(dark_mode_and_adblock_icons_stay_in_the_field_with_their_own_popups)
{
    auto settings = WebView::Settings::create_from_json(JsonObject {});
    QWidget window;
    Ladybird::LocationEdit field(&window, settings, make<EmptySuggestionProvider>());
    auto find_chip = [](Ladybird::LocationEdit& location, QString const& name) -> QToolButton* {
        for (auto* button : location.findChildren<QToolButton*>()) {
            if (button->accessibleName() == name)
                return button;
        }
        return nullptr;
    };
    auto* moon = find_chip(field, QStringLiteral("Force dark mode. Open site controls"));
    auto* shield = find_chip(field, QStringLiteral("Content blocking. Open site controls"));
    auto* star = field.findChild<QToolButton*>(QStringLiteral("LadybirdLocationAction"));
    VERIFY(moon && shield && star);
    for (auto* button : { moon, shield }) {
        EXPECT(button->size() == star->size());
        EXPECT(button->iconSize() == star->iconSize());
    }
    EXPECT(!moon->isHidden());
    EXPECT(!shield->isHidden());
    EXPECT(!moon->icon().isNull());
    EXPECT(!shield->icon().isNull());
    EXPECT(moon->toolButtonStyle() == Qt::ToolButtonIconOnly);
    EXPECT(shield->toolButtonStyle() == Qt::ToolButtonIconOnly);

    int opened_settings = 0;
    int opened_force_dark = 0;
    field.on_site_settings_requested = [&] { ++opened_settings; };
    field.on_force_dark_requested = [&] { ++opened_force_dark; };
    moon->click();
    EXPECT(opened_force_dark == 1);
    EXPECT(opened_settings == 0);
    shield->click();
    EXPECT(opened_settings == 1);
    EXPECT(opened_force_dark == 1);

    field.set_site_skin_active(true);
    EXPECT(!moon->isHidden());
    EXPECT(find_chip(field, QStringLiteral("Site skin active. Open site controls")));
    auto moon_pixels = moon->icon().pixmap(moon->iconSize()).toImage();
    field.set_site_skin_active(true, true);
    EXPECT(find_chip(field, QStringLiteral("Force light mode active. Open site controls")));
    EXPECT(moon_pixels != moon->icon().pixmap(moon->iconSize()).toImage());
    field.set_site_skin_active(false);
    EXPECT(moon_pixels == moon->icon().pixmap(moon->iconSize()).toImage());
    EXPECT(!moon->isHidden());
    EXPECT(find_chip(field, QStringLiteral("Force dark mode. Open site controls")));

    field.set_adblock_active(true);
    EXPECT(!shield->isHidden());
    EXPECT(find_chip(field, QStringLiteral("Content blocking on. Open site controls")));
    field.set_adblock_active(false);
    EXPECT(!shield->isHidden());
    EXPECT(find_chip(field, QStringLiteral("Content blocking. Open site controls")));
}

TEST_CASE(first_click_selects_the_full_url_toward_the_clicked_end)
{
    auto settings = WebView::Settings::create_from_json(JsonObject {});
    QWidget window;
    QWidget other(&window);
    other.setFocusPolicy(Qt::StrongFocus);
    Ladybird::LocationEdit field(&window, settings, make<EmptySuggestionProvider>());
    field.resize(650, 36);
    window.show();
    auto address = "https://example.test/a/long/address/that/extends/beyond/the/visible/field/and/needs/to/scroll/to/show/the/selected/end"sv;
    field.set_url(URL::Parser::basic_parse(address));

    auto click = [&](qreal x) {
        QPointF point(x, field.height() / 2);
        auto global = field.mapToGlobal(point);
        QMouseEvent press(QEvent::MouseButtonPress, point, global, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(&field, &press);
        QMouseEvent release(QEvent::MouseButtonRelease, point, global, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(&field, &release);
    };
    for (int offset : { -1, 0, 1 }) {
        other.setFocus();
        QCoreApplication::processEvents();
        field.setFocus(Qt::MouseFocusReason);
        auto area = field.contentsRect().marginsRemoved(field.textMargins());
        field.resize(field.width() - area.width() % 3, field.height());
        area = field.contentsRect().marginsRemoved(field.textMargins());
        auto boundary = area.left() + area.width() / 3;
        click(boundary + offset);
        EXPECT_EQ(field.selectedText(), QString::fromUtf8(address.characters_without_null_termination(), address.length()));
        EXPECT_EQ(field.cursorPosition(), offset < 0 ? 0 : static_cast<int>(address.length()));
        click(area.left() + 20);
        EXPECT(!field.hasSelectedText());
    }
}
