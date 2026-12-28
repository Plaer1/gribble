/*
 * Copyright (c) 2026-present, the Ladybird developers.
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <UI/Qt/ChromeStyle.h>
#include <UI/Qt/StringUtils.h>
#include <UI/Qt/ForceDarkPopover.h>
#include <UI/Qt/Icon.h>
#include <UI/Qt/Theme.h>

#include <LibWebView/BrowsingSession.h>
#include <QSignalBlocker>
#include <QHBoxLayout>
#include <QVBoxLayout>

namespace Ladybird {

static QPushButton* make_link(QWidget& parent, QString const& title)
{
    auto* button = new QPushButton(title, &parent);
    button->setObjectName("LadybirdPopoverLink");
    button->setCursor(Qt::PointingHandCursor);
    button->setAttribute(Qt::WA_LayoutUsesWidgetRect);
    return button;
}

ForceDarkPopover::ForceDarkPopover(QWidget* parent, WebView::Settings& settings)
    : Popover(parent)
    , WebView::SettingsObserver(settings)
    , m_settings(settings)
{
    setAccessibleName(QObject::tr("Force dark mode"));
    card().setObjectName("LadybirdSiteSettingsPopover");

    auto* outer = new QVBoxLayout(&card());
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);

    auto* header = new QWidget(&card());
    auto* header_layout = new QHBoxLayout(header);
    header_layout->setContentsMargins(16, 10, 16, 6);
    header_layout->setSpacing(10);
    m_icon = new QLabel(header);
    m_icon->setObjectName("LadybirdSiteSettingsFavicon");
    m_icon->setFixedSize(24, 24);
    m_icon->setAlignment(Qt::AlignCenter);
    header_layout->addWidget(m_icon);
    auto* title_stack = new QVBoxLayout;
    title_stack->setSpacing(2);
    m_title = new QLabel(header);
    m_title->setObjectName("LadybirdPopoverHeading");
    m_title->setWordWrap(true);
    m_title->setMinimumWidth(0);
    title_stack->addWidget(m_title);
    m_host_label = new QLabel(header);
    m_host_label->setObjectName("LadybirdSiteSettingsHost");
    m_host_label->setTextFormat(Qt::PlainText);
    m_host_label->setWordWrap(true);
    m_host_label->setMinimumWidth(0);
    title_stack->addWidget(m_host_label);
    header_layout->addLayout(title_stack, 1);
    outer->addWidget(header);

    m_status_label = new QLabel(&card());
    m_status_label->setObjectName("LadybirdSiteSettingsDetail");
    m_status_label->setWordWrap(true);
    m_status_label->setMinimumWidth(0);
    m_status_label->setContentsMargins(16, 0, 16, 8);
    outer->addWidget(m_status_label);

    auto* row = new QWidget(&card());
    auto* row_layout = new QHBoxLayout(row);
    row_layout->setContentsMargins(16, 4, 16, 8);
    row_layout->setSpacing(10);
    auto* label = new QLabel(QObject::tr("This site"), row);
    label->setMinimumWidth(0);
    row_layout->addWidget(label, 1);
    m_override = new QComboBox(row);
    m_override->setAccessibleName(QObject::tr("Website dark appearance override for this site"));
    m_override->setMinimumContentsLength(16);
    m_override->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_override->setMaximumWidth(205);
    m_override->addItem(QObject::tr("Use global rule"), -1);
    m_override->addItem(QObject::tr("Always request dark"), 1);
    m_override->addItem(QObject::tr("Never request dark"), 0);
    m_override->addItem(QObject::tr("Background only"), 2);
    m_override->setToolTip(QObject::tr("Saved site override. This is the configured request, not whether a filter is applied to an already-dark page."));
    QObject::connect(m_override, &QComboBox::currentIndexChanged, this, [this](int) {
        if (!m_site_supported || m_host.is_empty())
            return;
        auto decision = m_override->currentData().toInt();
        if (decision >= 0)
            m_settings.set_force_dark_for_host(m_host, decision == 1, m_private_window ? WebView::IsPrivate::Yes : WebView::IsPrivate::No, decision == 2);
        else if (m_private_window)
            m_settings.reset_private_force_dark_for_host(m_host);
        else
            m_settings.reset_host_setting(WebView::HostSetting::ForceDark, m_host);
    });
    row_layout->addWidget(m_override);
    outer->addWidget(row);

    auto* links = new QWidget(&card());
    auto* links_layout = new QVBoxLayout(links);
    links_layout->setContentsMargins(12, 0, 12, 10);
    links_layout->setSpacing(2);
    m_background_link = make_link(*links, QObject::tr("Background picker"));
    m_background_link->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_background_link->setToolTip(QObject::tr("Pick an element to give it a semi-opaque card background on this site."));
    QObject::connect(m_background_link, &QPushButton::clicked, this, [this] {
        close();
        if (on_pick_background)
            on_pick_background();
    });
    links_layout->addWidget(m_background_link);
    m_invert_link = make_link(*links, QObject::tr("Dark mode picker"));
    m_invert_link->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_invert_link->setToolTip(QObject::tr("Pick an element to make it dark mode on this site — light backgrounds go dark and text goes light, keeping colours right."));
    QObject::connect(m_invert_link, &QPushButton::clicked, this, [this] {
        close();
        if (on_pick_invert)
            on_pick_invert();
    });
    links_layout->addWidget(m_invert_link);

    m_reset_styles = make_link(*links, QObject::tr("Reset site picks"));
    m_reset_styles->setToolTip(QObject::tr("Reset element styles for this site"));
    QObject::connect(m_reset_styles, &QPushButton::clicked, this, [this] {
        if (m_site_supported && !m_private_window && !m_host.is_empty())
            m_settings.reset_site_element_styles(m_host);
    });
    links_layout->addWidget(m_reset_styles);
    m_appearance_link = make_link(*links, QObject::tr("Full appearance settings…"));
    m_appearance_link->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    QObject::connect(m_appearance_link, &QPushButton::clicked, this, [this] {
        close();
        if (on_open_appearance_settings)
            on_open_appearance_settings();
    });
    links_layout->addWidget(m_appearance_link);
    outer->addWidget(links);

    setFixedWidth(320);
}

void ForceDarkPopover::set_site(String const& host, bool site_supported, bool private_window, bool skin_active, bool skin_light)
{
    m_host = host;
    m_site_supported = site_supported;
    m_private_window = private_window;
    m_host_label->setText(m_host.is_empty() ? QObject::tr("This page") : qstring_from_ak_string(m_host));
    content_settings_changed();
    m_override->setEnabled(site_supported && !m_host.is_empty());
    auto picker_enabled = site_supported && !private_window && !m_host.is_empty();
    m_background_link->setEnabled(picker_enabled);
    m_invert_link->setEnabled(picker_enabled);
    set_skin(skin_active, skin_light);
}

void ForceDarkPopover::content_settings_changed()
{
    auto const& content = m_settings.content_settings();
    m_reset_styles->setEnabled(m_site_supported && !m_private_window && !m_host.is_empty()
        && (content.element_background_selectors_per_host.contains(m_host) || content.element_invert_selectors_per_host.contains(m_host)));
    auto explicit_override = content.force_dark_per_host.get(m_host);
    if (m_private_window && m_settings.has_private_force_dark_for_host(m_host))
        explicit_override = m_settings.force_dark_for_host(m_host, WebView::IsPrivate::Yes);
    QSignalBlocker blocker(m_override);
    auto choice = explicit_override.has_value() ? static_cast<int>(*explicit_override) : -1;
    if (m_settings.background_only_for_host(m_host, m_private_window ? WebView::IsPrivate::Yes : WebView::IsPrivate::No))
        choice = 2;
    m_override->setCurrentIndex(m_override->findData(choice));
    update_status();
}

void ForceDarkPopover::set_skin(bool active, bool light)
{
    m_skin_active = active;
    m_skin_light = active && light;
    m_title->setText(m_skin_light ? tr("Force light mode") : tr("Force dark mode"));
    setAccessibleName(m_title->text());
    m_icon->setPixmap(create_chrome_icon(m_skin_light ? ChromeIcon::Sun : ChromeIcon::Moon, Theme::panel(*this).body).pixmap(QSize(16, 16), devicePixelRatioF()));
    update_status();
}

void ForceDarkPopover::update_status()
{
    QString status;
    if (!m_site_supported)
        status = QObject::tr("Force dark is available on HTTP and HTTPS pages.");
    else if (m_private_window)
        status = QObject::tr("Changes in this private window are temporary.");
    else if (m_override->currentData().toInt() == 2)
        status = QObject::tr("Gribble shows your background and keeps this site’s colors.");
    else if (m_skin_active)
        status = m_skin_light ? tr("Gribble is forcing light mode on this site.") : tr("Gribble is forcing dark mode on this site.");
    else
        status = QObject::tr("This site is following the global Force dark rule.");
    m_status_label->setText(status);
}

void ForceDarkPopover::update_chrome_style(QPalette const& palette)
{
    setPalette(palette);
    setStyleSheet(ChromeStyle::site_settings_popover_style_sheet(palette));
    update();
}

}
