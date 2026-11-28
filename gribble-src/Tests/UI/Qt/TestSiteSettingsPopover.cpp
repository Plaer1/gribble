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
#include <LibWebView/Customization/SiteHotlist.h>
#include <LibWebView/Settings.h>
#include <UI/Qt/ChromeStyle.h>
#include <UI/Qt/SiteCustomizationsPopover.h>
#include <UI/Qt/SiteSettingsPopover.h>

#include <QCheckBox>
#include <QCoreApplication>
#include <QEventLoop>
#include <QFont>
#include <QLabel>
#include <QLayout>
#include <QMenu>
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

static QCheckBox& force_dark_switch(Ladybird::SiteSettingsPopover& popover)
{
    for (auto* widget : popover.findChildren<QCheckBox*>()) {
        if (widget->accessibleName() == "Force dark mode on this site")
            return *widget;
    }
    VERIFY_NOT_REACHED();
}

static QPushButton& reset_button(Ladybird::SiteSettingsPopover& popover)
{
    for (auto* widget : popover.findChildren<QPushButton*>()) {
        if (widget->text() == "Reset permissions")
            return *widget;
    }
    VERIFY_NOT_REACHED();
}

TEST_CASE(force_dark_switch_saves_explicit_choices_and_observes_changes)
{
    remove_settings();
    ScopeGuard cleanup { remove_settings };
    auto settings = WebView::Settings::create(settings_path());
    Ladybird::SiteSettingsPopover popover(nullptr, settings);
    popover.set_site(site_for());
    auto& toggle = force_dark_switch(popover);
    EXPECT(toggle.isEnabled());
    EXPECT(!toggle.isChecked());
    EXPECT(!reset_button(popover).isEnabled());
    toggle.click();
    EXPECT(settings.force_dark_for_host("example.com"sv));
    toggle.click();
    EXPECT_EQ(settings.content_settings().force_dark_per_host.get("example.com"sv), false);
    EXPECT(reset_button(popover).isEnabled());
    settings.set_force_dark_for_host("example.com"_string, true);
    EXPECT(toggle.isChecked());
    reset_button(popover).click();
    EXPECT(!toggle.isChecked());
    EXPECT(!settings.content_settings().force_dark_per_host.contains("example.com"sv));
    EXPECT(!reset_button(popover).isEnabled());
}

TEST_CASE(private_site_controls_apply_saved_choices_without_changing_them)
{
    remove_settings();
    ScopeGuard cleanup { remove_settings };
    auto settings = WebView::Settings::create(settings_path());
    settings.set_force_dark_for_host("example.com"_string, true);
    settings.add_autoplay_site_filter("https://example.com"_string, Web::HTML::AutoplayPolicy::AllowAudioAndVideo);
    Ladybird::SiteSettingsPopover popover(nullptr, settings);
    popover.set_site(site_for("example.com"_string, true));
    auto& toggle = force_dark_switch(popover);
    EXPECT(!toggle.isEnabled());
    EXPECT(toggle.isChecked());
    toggle.click();
    reset_button(popover).click();
    EXPECT_EQ(settings.content_settings().force_dark_per_host.get("example.com"sv), true);
}

TEST_CASE(blob_site_uses_the_default_without_changing_its_origin_host_override)
{
    remove_settings();
    ScopeGuard cleanup { remove_settings };
    auto settings = WebView::Settings::create(settings_path());
    settings.set_force_dark_for_host("example.com"_string, true);
    Ladybird::SiteSettingsPopover popover(nullptr, settings);
    popover.set_site(site_for());
    EXPECT(force_dark_switch(popover).isChecked());
    auto url = URL::Parser::basic_parse("blob:https://example.com/1234"sv).release_value();
    auto site = site_for();
    site.origin = url.origin();
    site.host_for_settings = WebView::host_for_settings(url);
    popover.set_site(move(site));
    auto& toggle = force_dark_switch(popover);
    EXPECT(!toggle.isEnabled());
    EXPECT(!toggle.isChecked());
    EXPECT(!reset_button(popover).isEnabled());
    toggle.click();
    EXPECT_EQ(settings.content_settings().force_dark_per_host.get("example.com"sv), true);

    settings.add_autoplay_site_filter("https://example.com"_string, Web::HTML::AutoplayPolicy::AllowAudioAndVideo);
    EXPECT(reset_button(popover).isEnabled());
    reset_button(popover).click();
    EXPECT(settings.autoplay_settings().site_filters.is_empty());
    EXPECT_EQ(settings.content_settings().force_dark_per_host.get("example.com"sv), true);

    auto content = settings.content_settings();
    content.enable_force_dark = true;
    settings.set_content_settings(move(content));
    EXPECT(toggle.isChecked());
    EXPECT(!toggle.isEnabled());
    EXPECT_EQ(settings.content_settings().force_dark_per_host.size(), 1u);
}

TEST_CASE(canceling_autoplay_does_not_reset_force_dark)
{
    remove_settings();
    ScopeGuard cleanup { remove_settings };
    auto settings = WebView::Settings::create(settings_path());
    settings.set_force_dark_for_host("example.com"_string, true);
    Core::EventLoop event_loop;
    Ladybird::SiteSettingsPopover popover(nullptr, settings);
    popover.set_site(site_for());
    popover.show();
    QPushButton* autoplay = nullptr;
    for (auto* button : popover.findChildren<QPushButton*>()) {
        if (button->objectName() == "LadybirdPopoverValueButton")
            autoplay = button;
    }
    VERIFY(autoplay);
    bool closed_menu = false;
    QTimer::singleShot(0, &popover, [&] {
        auto* menu = popover.findChild<QMenu*>();
        EXPECT(menu);
        if (!menu)
            return;
        closed_menu = true;
        menu->close();
    });
    autoplay->click();
    EXPECT(closed_menu);
    EXPECT_EQ(settings.content_settings().force_dark_per_host.get("example.com"sv), true);
    EXPECT(force_dark_switch(popover).isChecked());
}

TEST_CASE(customization_link_opens_the_combined_manager)
{
    remove_settings();
    ScopeGuard cleanup { remove_settings };
    auto settings = WebView::Settings::create(settings_path());
    Ladybird::SiteSettingsPopover popover(nullptr, settings);
    popover.set_site(site_for());
    popover.show();

    size_t opened = 0;
    popover.on_open_site_customizations = [&] { ++opened; };

    QPushButton* customizations = nullptr;
    for (auto* button : popover.findChildren<QPushButton*>()) {
        if (button->text() == "Scripts and user CSS for this site…")
            customizations = button;
    }
    VERIFY(customizations);
    EXPECT(customizations->isEnabled());
    customizations->click();
    EXPECT_EQ(opened, 1u);
}

TEST_CASE(browser_pages_disable_site_mutations_and_site_customization_link)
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

    EXPECT(!force_dark_switch(popover).isEnabled());
    EXPECT(!reset_button(popover).isEnabled());

    QCheckBox* content_blocking = nullptr;
    QPushButton* autoplay = nullptr;
    QPushButton* block_element = nullptr;
    QPushButton* zap_element = nullptr;
    bool all_site_settings_enabled = false;
    bool filter_settings_enabled = false;
    QPushButton* site_customizations = nullptr;
    for (auto* checkbox : popover.findChildren<QCheckBox*>()) {
        if (checkbox->accessibleName() == "Content blocking on this site")
            content_blocking = checkbox;
    }
    for (auto* button : popover.findChildren<QPushButton*>()) {
        if (button->text() == "Unavailable")
            autoplay = button;
        else if (button->text() == "Block element…")
            block_element = button;
        else if (button->text() == "Temporarily hide…")
            zap_element = button;
        else if (button->text() == "All site settings") {
            all_site_settings_enabled = button->isEnabled();
        } else if (button->text() == "Filter settings…") {
            filter_settings_enabled = button->isEnabled();
        } else if (button->text() == "Scripts and user CSS for this site…") {
            site_customizations = button;
        }
    }

    VERIFY(content_blocking);
    VERIFY(autoplay);
    VERIFY(block_element);
    VERIFY(zap_element);
    VERIFY(site_customizations);

    QEventLoop visibility_event_loop;
    QTimer visibility_poll;
    visibility_poll.setInterval(5);
    QObject::connect(&visibility_poll, &QTimer::timeout, &visibility_event_loop, [&] {
        if (block_element->isVisible() && zap_element->isVisible())
            visibility_event_loop.quit();
    });
    QTimer::singleShot(500, &visibility_event_loop, &QEventLoop::quit);
    visibility_poll.start();
    visibility_event_loop.exec();
    visibility_poll.stop();

    EXPECT(!content_blocking->isEnabled());
    EXPECT(!autoplay->isEnabled());
    EXPECT(block_element->isVisible());
    EXPECT(!block_element->isEnabled());
    EXPECT(zap_element->isVisible());
    EXPECT(!zap_element->isEnabled());
    EXPECT(all_site_settings_enabled);
    EXPECT(filter_settings_enabled);
    EXPECT(!site_customizations->isEnabled());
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
    EXPECT_EQ(page->width(), scroll_area->viewport()->width());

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

TEST_CASE(site_customization_flyout_layout_switches_and_persists_per_profile)
{
    QTemporaryDir temporary_directory;
    EXPECT(temporary_directory.isValid());
    auto profile_a_settings = temporary_directory.filePath(QStringLiteral("profile-a.ini"));
    auto profile_b_settings = temporary_directory.filePath(QStringLiteral("profile-b.ini"));
    auto popover_style = Ladybird::ChromeStyle::site_settings_popover_style_sheet(QPalette {});
    EXPECT(popover_style.contains(QStringLiteral("QPushButton#LadybirdSiteCustomizationTab[active=\"true\"]")));
    EXPECT(popover_style.contains(QStringLiteral("QWidget#LadybirdSiteStylesSection")));
    EXPECT(popover_style.contains(QStringLiteral("QPushButton#LadybirdSiteCustomizationLayoutSwitch")));
    auto find_button = [](Ladybird::SiteCustomizationsPopover& popover, QString const& accessible_name) -> QPushButton* {
        for (auto* button : popover.findChildren<QPushButton*>()) {
            if (button->accessibleName() == accessible_name)
                return button;
        }
        return nullptr;
    };

    {
        Ladybird::SiteCustomizationsPopover popover(nullptr, profile_a_settings);
        auto* scripts = popover.findChild<QWidget*>("LadybirdSiteScriptsSection");
        auto* styles = popover.findChild<QWidget*>("LadybirdSiteStylesSection");
        auto* layout_switch = find_button(popover, QStringLiteral("Switch site customizations layout"));
        auto* scripts_tab = find_button(popover, QStringLiteral("Show scripts tab"));
        auto* styles_tab = find_button(popover, QStringLiteral("Show user CSS tab"));
        EXPECT(scripts);
        EXPECT(styles);
        EXPECT(layout_switch);
        EXPECT(scripts_tab);
        EXPECT(styles_tab);
        EXPECT(scripts_tab->property("active").toBool());
        EXPECT(!styles_tab->property("active").toBool());
        EXPECT(!scripts->isHidden());
        EXPECT(styles->isHidden());
        EXPECT_EQ(layout_switch->text(), QStringLiteral("Columns"));

        layout_switch->click();
        EXPECT(!scripts->isHidden());
        EXPECT(!styles->isHidden());
        EXPECT_EQ(layout_switch->text(), QStringLiteral("Tabs"));
        EXPECT(popover.card().width() < 680);
    }

    {
        QSettings saved(profile_a_settings, QSettings::IniFormat);
        EXPECT(saved.value(QStringLiteral("siteCustomizations/columnsLayout"), false).toBool());
        Ladybird::SiteCustomizationsPopover restored(nullptr, profile_a_settings);
        auto* scripts = restored.findChild<QWidget*>("LadybirdSiteScriptsSection");
        auto* styles = restored.findChild<QWidget*>("LadybirdSiteStylesSection");
        auto* layout_switch = find_button(restored, QStringLiteral("Switch site customizations layout"));
        EXPECT(scripts);
        EXPECT(styles);
        EXPECT(layout_switch);
        EXPECT(!scripts->isHidden());
        EXPECT(!styles->isHidden());
        EXPECT_EQ(layout_switch->text(), QStringLiteral("Tabs"));

        Ladybird::SiteCustomizationsPopover separate_profile(nullptr, profile_b_settings);
        auto* separate_switch = find_button(separate_profile, QStringLiteral("Switch site customizations layout"));
        EXPECT(separate_switch);
        EXPECT_EQ(separate_switch->text(), QStringLiteral("Columns"));
        EXPECT(separate_profile.findChild<QWidget*>("LadybirdSiteStylesSection")->isHidden());

        layout_switch->click();
        EXPECT_EQ(layout_switch->text(), QStringLiteral("Columns"));
        auto* styles_tab = find_button(restored, QStringLiteral("Show user CSS tab"));
        EXPECT(styles_tab);
        styles_tab->click();
        EXPECT(styles_tab->property("active").toBool());
        EXPECT(scripts->isHidden());
        EXPECT(!styles->isHidden());
    }
}

TEST_CASE(site_customization_flyout_fits_wrapped_rows_and_pages_the_rest)
{
    auto scrollbar_style = Ladybird::ChromeStyle::open_clank_scrollbar_style_sheet();
    EXPECT(scrollbar_style.contains(QStringLiteral("QScrollBar:vertical")));
    EXPECT(scrollbar_style.contains(QStringLiteral("QScrollBar:horizontal")));
    EXPECT(scrollbar_style.contains(QStringLiteral("min-height: 28px")));
    EXPECT(scrollbar_style.contains(QStringLiteral("min-width: 28px")));

    constexpr int entry_count = 8;
    constexpr int font_sizes[] { 13, 18, 24 };
    int width_at_13 = 0;
    int width_at_18 = 0;
    int width_at_24 = 0;
    for (auto font_size : font_sizes) {
        for (auto window_size : { QSize(1200, 900), QSize(800, 600) }) {
            QWidget window;
            window.setGeometry(40, 50, window_size.width(), window_size.height());
            Ladybird::SiteCustomizationsPopover popover(&window);
            auto font = popover.font();
            font.setPixelSize(font_size);
            popover.setFont(font);

            auto site_url = "https://example.com/watch"_string;
            popover.set_site("example.com"_string, site_url, false, true);
            popover.expect_page(0);

            WebView::Customization::SiteHotlistPage page;
            page.current_url = site_url;
            page.activity_revision = 1;
            page.activity_complete = true;
            for (int index = 0; index < entry_count; ++index) {
                WebView::Customization::SiteHotlistRow row;
                row.installation_id = MUST(String::formatted("script-{}", index));
                row.name = MUST(String::formatted("YouTube Windowed Fullscreen {} with a deliberately long userscript name", index));
                row.enabled = true;
                row.metadata_matches = true;
                row.script_activity = "ran"_string;
                page.rows.append(move(row));
            }

            popover.set_page(page);
            EXPECT(popover.findChildren<QScrollArea*>().isEmpty());
            EXPECT(popover.card().height() <= 520);
            EXPECT(popover.card().width() <= window.width());
            auto shadow_margins = popover.layout()->contentsMargins();
            EXPECT(popover.card().height() <= window.height() - shadow_margins.top() - shadow_margins.bottom() - 24);
            if (window_size.width() == 1200) {
                if (font_size == 13)
                    width_at_13 = popover.card().width();
                else if (font_size == 18)
                    width_at_18 = popover.card().width();
                else
                    width_at_24 = popover.card().width();
            }

            auto visible_row_ids = [&] {
                QSet<QString> ids;
                for (auto* row : popover.findChildren<QWidget*>("LadybirdSiteCustomizationRow")) {
                    if (!row->isHidden())
                        ids.insert(row->property("siteCustomizationId").toString());
                }
                return ids;
            };
            auto reached_ids = QSet<QString> {};
            for (int step = 0; step < entry_count; ++step) {
                reached_ids.unite(visible_row_ids());
                if (reached_ids.size() == static_cast<qsizetype>(entry_count))
                    break;
                QPushButton* next = nullptr;
                for (auto* button : popover.findChildren<QPushButton*>()) {
                    if (button->accessibleName() == QStringLiteral("Show next matching customization"))
                        next = button;
                }
                if (!next || next->isHidden())
                    break;
                next->click();
            }
            reached_ids.unite(visible_row_ids());
            EXPECT_EQ(reached_ids.size(), static_cast<qsizetype>(entry_count));
        }
    }
    EXPECT(width_at_13 < width_at_18);
    EXPECT(width_at_18 < width_at_24);
}
