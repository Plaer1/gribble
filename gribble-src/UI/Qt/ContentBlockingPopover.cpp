/*
 * Copyright (c) 2026-present, the Ladybird developers.
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <UI/Qt/ChromeStyle.h>
#include <UI/Qt/ContentBlockingPopover.h>
#include <UI/Qt/Icon.h>
#include <UI/Qt/Popover.h>
#include <UI/Qt/StringUtils.h>
#include <UI/Qt/Theme.h>

#include <QHBoxLayout>
#include <QVBoxLayout>

namespace Ladybird {

static QPushButton* make_blocking_link(QWidget& parent, QString const& title)
{
    auto* button = new QPushButton(title, &parent);
    button->setObjectName("LadybirdPopoverLink");
    button->setCursor(Qt::PointingHandCursor);
    button->setAttribute(Qt::WA_LayoutUsesWidgetRect);
    return button;
}

ContentBlockingPopover::ContentBlockingPopover(QWidget* parent)
    : Popover(parent)
{
    setAccessibleName("Content blocking");
    card().setObjectName("LadybirdSiteSettingsPopover");

    auto* outer = new QVBoxLayout(&card());
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);

    auto* header = new QWidget(&card());
    auto* header_layout = new QHBoxLayout(header);
    header_layout->setContentsMargins(16, 10, 16, 6);
    header_layout->setSpacing(10);
    auto* icon = new QLabel(header);
    icon->setObjectName("LadybirdSiteSettingsFavicon");
    icon->setFixedSize(24, 24);
    icon->setAlignment(Qt::AlignCenter);
    icon->setPixmap(create_chrome_icon(ChromeIcon::ContentBlocking, Theme::panel().body).pixmap(QSize(16, 16), devicePixelRatioF()));
    header_layout->addWidget(icon);
    auto* title_stack = new QVBoxLayout;
    title_stack->setSpacing(2);
    auto* title = new QLabel(QStringLiteral("Content blocking"), header);
    title->setObjectName("LadybirdPopoverHeading");
    title->setWordWrap(true);
    title->setMinimumWidth(0);
    title_stack->addWidget(title);
    m_host_label = new QLabel(header);
    m_host_label->setObjectName("LadybirdSiteSettingsHost");
    m_host_label->setTextFormat(Qt::PlainText);
    m_host_label->setWordWrap(true);
    m_host_label->setMinimumWidth(0);
    title_stack->addWidget(m_host_label);
    header_layout->addLayout(title_stack, 1);
    outer->addWidget(header);

    auto* switch_row = new QWidget(&card());
    auto* switch_layout = new QHBoxLayout(switch_row);
    switch_layout->setContentsMargins(16, 4, 16, 2);
    switch_layout->setSpacing(10);
    auto* switch_label = new QLabel(QStringLiteral("Block content on this site"), switch_row);
    switch_label->setWordWrap(true);
    switch_label->setMinimumWidth(0);
    switch_layout->addWidget(switch_label, 1);
    m_toggle = new PopoverSwitch(switch_row);
    m_toggle->setAccessibleName(QStringLiteral("Content blocking on this site"));
    QObject::connect(m_toggle, &QCheckBox::toggled, this, [this](bool enabled) {
        if (m_site_supported && on_content_blocking_toggle)
            on_content_blocking_toggle(enabled);
    });
    switch_layout->addWidget(m_toggle);
    outer->addWidget(switch_row);

    m_status_label = new QLabel(&card());
    m_status_label->setObjectName("LadybirdSiteSettingsDetail");
    m_status_label->setWordWrap(true);
    m_status_label->setMinimumWidth(0);
    m_status_label->setContentsMargins(16, 0, 16, 6);
    outer->addWidget(m_status_label);

    m_blocked_label = new QLabel(&card());
    m_blocked_label->setObjectName("LadybirdSiteSettingsDetail");
    m_blocked_label->setContentsMargins(16, 0, 16, 6);
    outer->addWidget(m_blocked_label);

    auto* links = new QWidget(&card());
    auto* links_layout = new QVBoxLayout(links);
    links_layout->setContentsMargins(16, 2, 16, 10);
    links_layout->setSpacing(2);
    m_block_element = make_blocking_link(*links, QStringLiteral("Block element…"));
    m_block_element->setAccessibleName(QStringLiteral("Block an element on this page"));
    QObject::connect(m_block_element, &QPushButton::clicked, this, [this] {
        close();
        if (m_site_supported && on_pick_element)
            on_pick_element();
    });
    links_layout->addWidget(m_block_element);
    m_zap_element = make_blocking_link(*links, QStringLiteral("Temporarily hide…"));
    m_zap_element->setAccessibleName(QStringLiteral("Temporarily hide elements until this page reloads"));
    QObject::connect(m_zap_element, &QPushButton::clicked, this, [this] {
        close();
        if (m_site_supported && on_zap_element)
            on_zap_element();
    });
    links_layout->addWidget(m_zap_element);
    m_filter_settings = make_blocking_link(*links, QStringLiteral("Filter settings…"));
    m_filter_settings->setAccessibleName(QStringLiteral("Open filter settings"));
    QObject::connect(m_filter_settings, &QPushButton::clicked, this, [this] {
        close();
        if (on_open_filter_settings)
            on_open_filter_settings();
    });
    links_layout->addWidget(m_filter_settings);
    outer->addWidget(links);

    setFixedWidth(320);
}

void ContentBlockingPopover::set_site(String const& host, bool site_supported, bool private_window, bool browser_page)
{
    m_host = host;
    m_site_supported = site_supported;
    m_private_window = private_window;
    m_browser_page = browser_page;
    m_host_label->setText(m_host.is_empty() ? QStringLiteral("This page") : qstring_from_ak_string(m_host));
    update_status();
}

void ContentBlockingPopover::set_content_blocking(WebView::ContentBlockingSnapshot const& blocking)
{
    m_blocking = blocking;
    QSignalBlocker blocker(m_toggle);
    m_toggle->setChecked(m_site_supported && blocking.enabled());
    m_toggle->setEnabled(m_site_supported && blocking.can_toggle());
    auto count = qformatted("{}", blocking.blocked_resources.size());
    m_blocked_label->setText(blocking.enabled() && m_site_supported
            ? qformatted("{} blocked on this page", count)
            : QString {});
    m_block_element->setEnabled(m_site_supported && blocking.enabled());
    m_zap_element->setEnabled(m_site_supported && blocking.enabled());
    update_status();
}

void ContentBlockingPopover::update_status()
{
    QString status;
    if (!m_site_supported) {
        status = m_browser_page
            ? QStringLiteral("Site-specific controls are unavailable on browser pages.")
            : QStringLiteral("This page has no site-specific controls.");
    } else {
        switch (m_blocking.state) {
        case WebView::ContentBlockingState::Unavailable:
            status = QStringLiteral("Blocking controls are unavailable for this page.");
            break;
        case WebView::ContentBlockingState::Disabled:
            status = QStringLiteral("Blocking is off globally. Turn it on in Filter settings to use element filters.");
            break;
        case WebView::ContentBlockingState::SiteDisabled:
            status = QStringLiteral("Blocking is turned off for this site. Turn it on above to use element filters.");
            break;
        case WebView::ContentBlockingState::Enabled:
            status = QStringLiteral("Saved filters apply to this site. Temporary hides last until this page reloads.");
            break;
        case WebView::ContentBlockingState::NoRules:
            status = QStringLiteral("Blocking is on, but no filter rules are active yet.");
            break;
        }
    }
    m_status_label->setText(status);
}

void ContentBlockingPopover::update_chrome_style(QPalette const& palette)
{
    setPalette(palette);
    setStyleSheet(ChromeStyle::site_settings_popover_style_sheet(palette));
    update();
}

}
