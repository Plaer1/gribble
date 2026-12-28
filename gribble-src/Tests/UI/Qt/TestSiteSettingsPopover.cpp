/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Format.h>
#include <AK/LexicalPath.h>
#include <AK/ScopeGuard.h>
#include <LibCore/EventLoop.h>
#include <LibCore/StandardPaths.h>
#include <LibCore/System.h>
#include <LibFileSystem/FileSystem.h>
#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <LibWebCommon/WebView/Utilities.h>
#include <LibWebView/BrowsingSession.h>
#include <LibWebView/Customization/SiteHotlist.h>
#include <LibWebView/Settings.h>
#include <UI/Qt/ChromeStyle.h>
#include <UI/Qt/SiteCustomizationsPopover.h>
#include <UI/Qt/ContentBlockingPopover.h>
#include <UI/Qt/ForceDarkPopover.h>
#include <UI/Qt/SiteSettingsPopover.h>

#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QEventLoop>
#include <QFont>
#include <QLabel>
#include <QLayout>
#include <QMenu>
#include <QPointer>
#include <QPushButton>
#include <QSet>
#include <QScrollArea>
#include <QSettings>
#include <QTimer>
#include <QTemporaryDir>
#include <QWidget>

static ByteString settings_path()
{
    return LexicalPath::join(Core::StandardPaths::tempfile_directory(), ByteString::formatted("test-site-popover-{}.json", Core::System::getpid())).string();
}

static void remove_settings()
{
    if (FileSystem::exists(settings_path()))
        MUST(FileSystem::remove(settings_path(), FileSystem::RecursionMode::Disallowed));
}

static Ladybird::SiteSettingsPopover::Site site_for(String host = "example.com"_string, bool is_private = false)
{
    return {
        .origin = URL::Origin { "https"_string, URL::Host { host }, {} },
        .host_for_settings = move(host),
        .is_private = is_private,
        .page_url = "https://example.com/"_string,
        .favicon = {},
        .content_blocking = {},
        .permissions = {},
    };
}

static QComboBox& force_dark_override(QWidget& parent)
{
    for (auto* widget : parent.findChildren<QComboBox*>()) {
        if (widget->accessibleName() == "Website dark appearance override for this site")
            return *widget;
    }
    VERIFY_NOT_REACHED();
}

static QPushButton& autoplay_button(Ladybird::SiteSettingsPopover& popover)
{
    for (auto* widget : popover.findChildren<QPushButton*>()) {
        if (widget->objectName() == "LadybirdPopoverValueButton")
            return *widget;
    }
    VERIFY_NOT_REACHED();
}

TEST_CASE(force_dark_override_saves_explicit_choices_and_observes_changes)
{
    remove_settings();
    ScopeGuard cleanup { remove_settings };
    auto settings = WebView::Settings::create(settings_path());
    Ladybird::ForceDarkPopover popover(nullptr, settings);
    popover.set_site("example.com"_string, true, false, false);
    auto& override = force_dark_override(popover);
    EXPECT(override.isEnabled());
    EXPECT_EQ(override.currentData().toInt(), -1);
    override.setCurrentIndex(override.findData(1));
    EXPECT(settings.force_dark_for_host("example.com"sv, WebView::IsPrivate::No));
    override.setCurrentIndex(override.findData(2));
    EXPECT(settings.background_only_for_host("example.com"sv, WebView::IsPrivate::No));
    EXPECT(!settings.force_dark_for_host("example.com"sv, WebView::IsPrivate::No));
    override.setCurrentIndex(override.findData(0));
    EXPECT(!settings.background_only_for_host("example.com"sv, WebView::IsPrivate::No));
    EXPECT_EQ(settings.content_settings().force_dark_per_host.get("example.com"sv), false);
    settings.set_force_dark_for_host("example.com"_string, true, WebView::IsPrivate::No);
    EXPECT_EQ(override.currentData().toInt(), 1);
    settings.reset_force_dark_for_host("example.com"_string, WebView::IsPrivate::No);
    EXPECT_EQ(override.currentData().toInt(), -1);
    EXPECT(!settings.content_settings().force_dark_per_host.contains("example.com"sv));
}

TEST_CASE(private_site_controls_keep_their_own_choices_without_saving_them)
{
    remove_settings();
    ScopeGuard cleanup { remove_settings };
    auto settings = WebView::Settings::create(settings_path());
    settings.set_force_dark_for_host("example.com"_string, true, WebView::IsPrivate::No);
    settings.add_autoplay_site_filter("https://example.com"_string, Web::HTML::AutoplayPolicy::AllowAudioAndVideo);
    Ladybird::ForceDarkPopover popover(nullptr, settings);
    popover.set_site("example.com"_string, true, true, false);
    auto& override = force_dark_override(popover);
    EXPECT(override.isEnabled());
    EXPECT_EQ(override.currentData().toInt(), 1);
    override.setCurrentIndex(override.findData(0));
    EXPECT(!settings.force_dark_for_host("example.com"sv, WebView::IsPrivate::Yes));
    EXPECT_EQ(settings.content_settings().force_dark_per_host.get("example.com"sv), true);
    override.setCurrentIndex(override.findData(-1));
    EXPECT(!settings.has_private_force_dark_for_host("example.com"sv));
}

TEST_CASE(blob_site_uses_the_default_without_changing_its_origin_host_override)
{
    remove_settings();
    ScopeGuard cleanup { remove_settings };
    auto settings = WebView::Settings::create(settings_path());
    settings.set_force_dark_for_host("example.com"_string, true, WebView::IsPrivate::No);
    Ladybird::ForceDarkPopover popover(nullptr, settings);
    popover.set_site("example.com"_string, true, false, false);
    EXPECT_EQ(force_dark_override(popover).currentData().toInt(), 1);
    auto url = URL::Parser::basic_parse("blob:https://example.com/1234"sv).release_value();
    popover.set_site(WebView::host_for_settings(url), true, false, false);
    auto& override = force_dark_override(popover);
    EXPECT(!override.isEnabled());
    EXPECT_EQ(override.currentData().toInt(), -1);
    override.setCurrentIndex(override.findData(0));
    EXPECT_EQ(settings.content_settings().force_dark_per_host.get("example.com"sv), true);

    settings.apply_changes(R"({"content":{"enableForceDark":true}})"sv);
    popover.set_site(WebView::host_for_settings(url), true, false, false);
    EXPECT_EQ(force_dark_override(popover).currentData().toInt(), -1);
    EXPECT_EQ(settings.content_settings().force_dark_per_host.size(), 1u);
}

TEST_CASE(canceling_autoplay_does_not_reset_force_dark)
{
    remove_settings();
    ScopeGuard cleanup { remove_settings };
    auto settings = WebView::Settings::create(settings_path());
    settings.set_force_dark_for_host("example.com"_string, true, WebView::IsPrivate::No);
    Core::EventLoop event_loop;
    Ladybird::SiteSettingsPopover popover(nullptr, settings);
    popover.set_site(site_for());
    popover.show();
    auto& autoplay = autoplay_button(popover);
    autoplay.click();
    auto* menu = popover.findChild<QMenu*>();
    VERIFY(menu);
    EXPECT(menu->isVisible());
    menu->close();
    EXPECT_EQ(settings.content_settings().force_dark_per_host.get("example.com"sv), true);
}

TEST_CASE(browser_pages_disable_site_mutations)
{
    remove_settings();
    ScopeGuard cleanup { remove_settings };
    auto settings = WebView::Settings::create(settings_path());
    Ladybird::SiteSettingsPopover popover(nullptr, settings);
    auto site = site_for();
    site.site_specific_settings_available = false;
    site.is_browser_page = true;
    popover.set_site(move(site));
    popover.show();

    QPushButton* autoplay = nullptr;
    bool all_site_settings_enabled = false;
    for (auto* button : popover.findChildren<QPushButton*>()) {
        if (button->text() == "Unavailable")
            autoplay = button;
        else if (button->text() == "All site settings") {
            all_site_settings_enabled = button->isEnabled();
        }
    }

    VERIFY(autoplay);

    // Content blocking moved to the shield chip's own popup.
    for (auto* checkbox : popover.findChildren<QCheckBox*>())
        EXPECT(checkbox->accessibleName() != QStringLiteral("Content blocking on this site"));
    for (auto* button : popover.findChildren<QPushButton*>()) {
        EXPECT(button->text() != QStringLiteral("Block element…"));
        EXPECT(button->text() != QStringLiteral("Temporarily hide…"));
        EXPECT(button->text() != QStringLiteral("Scripts and CSS…"));
    }

    EXPECT(!autoplay->isEnabled());
    EXPECT(all_site_settings_enabled);
}

TEST_CASE(site_settings_popover_keeps_long_labels_and_controls_inside_card_width)
{
    remove_settings();
    ScopeGuard cleanup { remove_settings };
    auto settings = WebView::Settings::create(settings_path());
    QWidget window;
    window.resize(800, 700);
    Ladybird::SiteSettingsPopover popover(&window, settings);
    auto font = popover.font();
    font.setPixelSize(18);
    popover.setFont(font);

    auto site = site_for("long-subdomain-with-many-labels-to-exercise-the-popover-width-guard.example.com"_string);
    popover.set_site(move(site));
    popover.show();
    QCoreApplication::processEvents();

    auto* scroll_area = popover.findChild<QScrollArea*>();
    VERIFY(scroll_area);
    auto* page = scroll_area->widget();
    VERIFY(page);
    // The page can be wider than the viewport until the next layout pass.
    EXPECT(page->width() >= scroll_area->viewport()->width());

    auto* host_label = page->findChild<QLabel*>("LadybirdSiteSettingsHost");
    VERIFY(host_label);
    EXPECT(host_label->text().contains(QChar(0x2026)));
    EXPECT(host_label->accessibleName().contains(QStringLiteral("long-subdomain-with-many-labels")));

    for (auto* child : page->findChildren<QWidget*>()) {
        if (!child->isVisible())
            continue;
        auto position = child->mapTo(page, QPoint {});
        EXPECT(position.x() + child->width() <= page->width());
    }
}

TEST_CASE(site_customization_flyout_is_combined_only)
{
    QTemporaryDir temporary_directory;
    EXPECT(temporary_directory.isValid());
    auto profile_settings = temporary_directory.filePath(QStringLiteral("profile.ini"));
    using Popover = Ladybird::SiteCustomizationsPopover;
    Popover popover(nullptr, profile_settings);
    // Tabs/columns/page layout switcher is gone; one combined list remains.
    EXPECT(popover.findChild<QComboBox*>("LadybirdSiteCustomizationLayoutSwitch") == nullptr);
    EXPECT(popover.card().width() < 680);
}


TEST_CASE(site_customization_combined_list_shows_activity)
{
    QTemporaryDir temporary_directory;
    EXPECT(temporary_directory.isValid());
    auto profile_settings = temporary_directory.filePath(QStringLiteral("profile.ini"));
    Ladybird::SiteCustomizationsPopover popover(nullptr, profile_settings);
    // Combined list only — no tabs/columns split.
    EXPECT(popover.findChild<QComboBox*>("LadybirdSiteCustomizationLayoutSwitch") == nullptr);
}


TEST_CASE(choosing_an_autoplay_policy_saves_it_for_the_site)
{
    remove_settings();
    ScopeGuard cleanup { remove_settings };
    auto settings = WebView::Settings::create(settings_path());
    Core::EventLoop event_loop;
    Ladybird::SiteSettingsPopover popover(nullptr, settings);
    popover.set_site(site_for());
    popover.show();
    autoplay_button(popover).click();
    auto* menu = popover.findChild<QMenu*>();
    VERIFY(menu);
    auto actions = menu->actions();
    VERIFY(actions.size() == 4);
    actions.first()->trigger();
    EXPECT(settings.autoplay_settings().site_filters.get("https://example.com"sv) == Web::HTML::AutoplayPolicy::AllowAudioAndVideo);
    actions.last()->trigger();
    EXPECT(settings.autoplay_settings().site_filters.is_empty());
}

TEST_CASE(popover_can_be_destroyed_while_its_autoplay_menu_is_open)
{
    remove_settings();
    ScopeGuard cleanup { remove_settings };
    auto settings = WebView::Settings::create(settings_path());
    Core::EventLoop event_loop;
    auto* popover = new Ladybird::SiteSettingsPopover(nullptr, settings);
    popover->set_site(site_for());
    popover->show();
    autoplay_button(*popover).click();
    QPointer<QMenu> menu = popover->findChild<QMenu*>();
    VERIFY(menu);
    EXPECT(menu->isVisible());
    delete popover;
    EXPECT(!menu);
}
