/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <UI/Qt/ChromeStyle.h>
#include <UI/Qt/Icon.h>
#include <UI/Qt/SiteSettingsPopover.h>
#include <UI/Qt/StringUtils.h>
#include <UI/Qt/Theme.h>

#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QToolButton>
#include <QVBoxLayout>

namespace Ladybird {

static constexpr int POPOVER_WIDTH = 344;
static constexpr int ROW_HEIGHT = 36;
static constexpr int BLOCKED_RESOURCE_ROW_HEIGHT = 26;

static void add_separator(QWidget& parent, QVBoxLayout& layout, int top_margin, int bottom_margin)
{
    layout.addSpacing(top_margin);
    auto* separator = new QFrame(&parent);
    separator->setObjectName("LadybirdPopoverSeparator");
    separator->setFixedHeight(1);
    auto* row = new QHBoxLayout;
    row->setContentsMargins(10, 0, 10, 0);
    row->addWidget(separator);
    layout.addLayout(row);
    layout.addSpacing(bottom_margin);
}

static QLabel* create_icon(QWidget& parent)
{
    auto* label = new QLabel(&parent);
    label->setFixedSize(16, 16);
    return label;
}

static QPushButton* create_link(QWidget& parent, QString const& text)
{
    auto* link = new QPushButton(text, &parent);
    link->setObjectName("LadybirdPopoverLink");
    link->setCursor(Qt::PointingHandCursor);
    // NB: The platform style lays out a push button by a frame of its own rather than by the button, which would
    //     make it overlap its neighbors.
    link->setAttribute(Qt::WA_LayoutUsesWidgetRect);
    return link;
}

// The popover shows the site, and the settings that apply to it. Its content blocking leads on to what was blocked on
// the page, shown in place of the site until the popover goes back to it.
static QString autoplay_policy_name(Web::HTML::AutoplayPolicy policy)
{
    switch (policy) {
    case Web::HTML::AutoplayPolicy::AllowAudioAndVideo:
        return QStringLiteral("Allow");
    case Web::HTML::AutoplayPolicy::BlockAudio:
        return QStringLiteral("Block audio");
    case Web::HTML::AutoplayPolicy::BlockAudioAndVideo:
        return QStringLiteral("Block");
    }
    VERIFY_NOT_REACHED();
}

static QString permission_label(Web::Permissions::PermissionName name)
{
    switch (name) {
    case Web::Permissions::PermissionName::Geolocation:
        return QStringLiteral("Location");
    case Web::Permissions::PermissionName::Microphone:
        return QStringLiteral("Microphone");
    case Web::Permissions::PermissionName::Notifications:
        return QStringLiteral("Notifications");
    }
    VERIFY_NOT_REACHED();
}

static ChromeIcon permission_icon(Web::Permissions::PermissionName name)
{
    switch (name) {
    case Web::Permissions::PermissionName::Geolocation:
        return ChromeIcon::Location;
    case Web::Permissions::PermissionName::Microphone:
        return ChromeIcon::Microphone;
    case Web::Permissions::PermissionName::Notifications:
        return ChromeIcon::Notifications;
    }
    VERIFY_NOT_REACHED();
}

// The value a permission row shows for the site's decision; a site with none is asked.
static QString permission_decision_name(Optional<WebView::PermissionDecision> decision)
{
    if (!decision.has_value())
        return QStringLiteral("Ask");
    switch (*decision) {
    case WebView::PermissionDecision::Allow:
        return QStringLiteral("Allow");
    case WebView::PermissionDecision::AllowOnce:
        return QStringLiteral("Allow this time");
    case WebView::PermissionDecision::Block:
        return QStringLiteral("Block");
    }
    VERIFY_NOT_REACHED();
}

static QPushButton* create_value_button(QWidget& parent)
{
    auto* button = new QPushButton(&parent);
    button->setObjectName("LadybirdPopoverValueButton");
    button->setCursor(Qt::PointingHandCursor);
    button->setAttribute(Qt::WA_LayoutUsesWidgetRect);
    // NB: The chevron follows the value.
    button->setLayoutDirection(Qt::RightToLeft);
    button->setIconSize({ 12, 12 });
    return button;
}

SiteSettingsPopover::SiteSettingsPopover(QWidget* parent, WebView::Settings& settings)
    : Popover(parent)
    , WebView::SettingsObserver(settings)
    , m_settings(settings)
{
    setAccessibleName("Site settings");
    card().setObjectName("LadybirdSiteSettingsPopover");
    card().setFixedWidth(POPOVER_WIDTH);

    auto* pages = new QVBoxLayout(&card());
    pages->setContentsMargins(0, 0, 0, 0);
    pages->setSpacing(0);

    // The site page scrolls as a whole when its controls exceed the available screen height.
    m_site_page_scroll_area = new QScrollArea(&card());
    m_site_page_scroll_area->setWidgetResizable(true);
    m_site_page_scroll_area->setFrameShape(QFrame::NoFrame);
    m_site_page_scroll_area->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_site_page = new QWidget;
    m_site_page_scroll_area->setWidget(m_site_page);
    auto* layout = new QVBoxLayout(m_site_page);
    layout->setContentsMargins(6, 14, 6, 8);
    layout->setSpacing(0);

    auto* heading = new QHBoxLayout;
    heading->setContentsMargins(10, 0, 10, 0);
    heading->setSpacing(10);
    m_favicon = new QLabel(m_site_page);
    m_favicon->setFixedSize(28, 28);
    m_favicon->setAlignment(Qt::AlignCenter);
    m_favicon->setObjectName("LadybirdSiteSettingsFavicon");
    heading->addWidget(m_favicon);
    auto* heading_text = new QVBoxLayout;
    heading_text->setSpacing(2);
    m_host_label = new QLabel(m_site_page);
    m_host_label->setObjectName("LadybirdSiteSettingsHost");
    m_host_label->setTextFormat(Qt::PlainText);
    heading_text->addWidget(m_host_label);
    m_security_label = new QLabel(m_site_page);
    m_security_label->setObjectName("LadybirdSiteSettingsSecurity");
    m_security_label->setTextFormat(Qt::PlainText);
    heading_text->addWidget(m_security_label);
    heading->addLayout(heading_text, 1);
    layout->addLayout(heading);

    add_separator(*m_site_page, *layout, 12, 6);

    // Whether content blocking is on for the site, and what it blocked on the page.
    auto* blocking_row = new QHBoxLayout;
    blocking_row->setContentsMargins(10, 0, 10, 0);
    blocking_row->setSpacing(10);
    m_content_blocking_icon = create_icon(*m_site_page);
    blocking_row->addWidget(m_content_blocking_icon);
    auto* blocking_label = new QLabel("Content blocking", m_site_page);
    blocking_label->setFixedHeight(ROW_HEIGHT);
    blocking_row->addWidget(blocking_label, 1);
    m_content_blocking_switch = new PopoverSwitch(m_site_page);
    m_content_blocking_switch->setAccessibleName("Content blocking on this site");
    QObject::connect(m_content_blocking_switch, &QCheckBox::toggled, this, [this](bool enabled) {
        if (m_site_specific_settings_available && on_content_blocking_toggle)
            on_content_blocking_toggle(enabled);
    });
    blocking_row->addWidget(m_content_blocking_switch);
    layout->addLayout(blocking_row);
    m_content_blocking_status = new QLabel(m_site_page);
    m_content_blocking_status->setObjectName("LadybirdSiteSettingsDetail");
    m_content_blocking_status->setWordWrap(true);
    m_content_blocking_status->setContentsMargins(36, 0, 10, 4);
    layout->addWidget(m_content_blocking_status);

    m_blocked_row = new QPushButton(m_site_page);
    m_blocked_row->setObjectName("LadybirdPopoverRow");
    m_blocked_row->setAccessibleName("Blocked on this page");
    m_blocked_row->setFixedHeight(ROW_HEIGHT);
    m_blocked_row->setAttribute(Qt::WA_LayoutUsesWidgetRect);
    auto* blocked_row_layout = new QHBoxLayout(m_blocked_row);
    blocked_row_layout->setContentsMargins(10, 0, 10, 0);
    blocked_row_layout->setSpacing(10);
    // NB: A box layout puts no spacing after a spacer, so this spacer covers the icon and its spacing in the rows above.
    blocked_row_layout->addSpacing(26);
    auto* blocked_label = new QLabel("Blocked on this page", m_blocked_row);
    blocked_label->setAttribute(Qt::WA_TransparentForMouseEvents);
    blocked_row_layout->addWidget(blocked_label, 1);
    m_blocked_count = new QLabel(m_blocked_row);
    m_blocked_count->setObjectName("LadybirdSiteSettingsDetail");
    m_blocked_count->setAttribute(Qt::WA_TransparentForMouseEvents);
    blocked_row_layout->addWidget(m_blocked_count);
    m_blocked_row_chevron = new QLabel(m_blocked_row);
    m_blocked_row_chevron->setFixedSize(12, 12);
    m_blocked_row_chevron->setAttribute(Qt::WA_TransparentForMouseEvents);
    blocked_row_layout->addWidget(m_blocked_row_chevron);
    QObject::connect(m_blocked_row, &QPushButton::clicked, this, [this] { show_blocked_resources(true); });
    layout->addWidget(m_blocked_row);

    // Element picker (saves a rule to the personal filters) and zapper (removes elements until the page reloads).
    auto* element_links = new QVBoxLayout;
    element_links->setContentsMargins(30, 0, 10, 4);
    element_links->setSpacing(4);
    m_block_element_link = create_link(*m_site_page, "Block element…");
    m_block_element_link->setAccessibleName("Block an element on this page");
    m_block_element_link->setMinimumHeight(36);
    m_block_element_link->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    QObject::connect(m_block_element_link, &QPushButton::clicked, this, [this] {
        close();
        if (m_site_specific_settings_available && on_pick_element)
            on_pick_element();
    });
    element_links->addWidget(m_block_element_link);
    m_zap_element_link = create_link(*m_site_page, "Temporarily hide…");
    m_zap_element_link->setAccessibleName("Temporarily hide elements until this page reloads");
    m_zap_element_link->setMinimumHeight(36);
    m_zap_element_link->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    QObject::connect(m_zap_element_link, &QPushButton::clicked, this, [this] {
        close();
        if (m_site_specific_settings_available && on_zap_element)
            on_zap_element();
    });
    element_links->addWidget(m_zap_element_link);
    auto* blocking_settings_link = create_link(*m_site_page, "Filter settings…");
    blocking_settings_link->setAccessibleName("Open filter settings");
    blocking_settings_link->setMinimumHeight(36);
    blocking_settings_link->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    QObject::connect(blocking_settings_link, &QPushButton::clicked, this, [this] {
        close();
        if (on_open_filter_lists)
            on_open_filter_lists();
    });
    element_links->addWidget(blocking_settings_link);

    auto* user_scripts_link = create_link(*m_site_page, "User scripts…");
    user_scripts_link->setAccessibleName("Manage user scripts");
    user_scripts_link->setMinimumHeight(36);
    user_scripts_link->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    QObject::connect(user_scripts_link, &QPushButton::clicked, this, [this] {
        close();
        if (on_open_user_scripts)
            on_open_user_scripts();
    });
    element_links->addWidget(user_scripts_link);

    auto* user_styles_link = create_link(*m_site_page, "User styles / CSS…");
    user_styles_link->setAccessibleName("Manage user styles and CSS");
    user_styles_link->setMinimumHeight(36);
    user_styles_link->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    QObject::connect(user_styles_link, &QPushButton::clicked, this, [this] {
        close();
        if (on_open_user_styles)
            on_open_user_styles();
    });
    element_links->addWidget(user_styles_link);
    layout->addLayout(element_links);

    // Site-scoped customization controls use advisory metadata only. The list does not claim execution.
    add_separator(*m_site_page, *layout, 6, 6);
    auto* custom_heading = new QLabel("Scripts and styles for this site", m_site_page);
    custom_heading->setObjectName("LadybirdSiteSettingsHost");
    custom_heading->setContentsMargins(10, 0, 10, 4);
    layout->addWidget(custom_heading);
    m_scripts_site_gate = new PopoverCheckBox("Allow userscripts on this site", m_site_page);
    m_styles_site_gate = new PopoverCheckBox("Allow user styles on this site", m_site_page);
    for (auto* gate : { m_scripts_site_gate, m_styles_site_gate }) {
        gate->setContentsMargins(10, 0, 10, 0);
        layout->addWidget(gate);
    }
    QObject::connect(m_scripts_site_gate, &QCheckBox::toggled, this, [this](bool enabled) {
        if (m_site_specific_settings_available && !m_is_private && on_site_global_gate_toggle)
            on_site_global_gate_toggle(false, enabled);
    });
    QObject::connect(m_styles_site_gate, &QCheckBox::toggled, this, [this](bool enabled) {
        if (m_site_specific_settings_available && !m_is_private && on_site_global_gate_toggle)
            on_site_global_gate_toggle(true, enabled);
    });
    m_site_customization_status = new QLabel("Open a web page to see installed customizations.", m_site_page);
    m_site_customization_status->setObjectName("LadybirdSiteSettingsDetail");
    m_site_customization_status->setTextFormat(Qt::PlainText);
    m_site_customization_status->setWordWrap(true);
    m_site_customization_status->setContentsMargins(10, 0, 10, 4);
    layout->addWidget(m_site_customization_status);
    m_site_customization_rows = new QWidget(m_site_page);
    m_site_customization_layout = new QVBoxLayout(m_site_customization_rows);
    m_site_customization_layout->setContentsMargins(0, 0, 0, 0);
    m_site_customization_layout->setSpacing(4);
    layout->addWidget(m_site_customization_rows);
    m_site_customization_more = new QPushButton("Show more", m_site_page);
    m_site_customization_more->setVisible(false);
    m_site_customization_more->setAttribute(Qt::WA_LayoutUsesWidgetRect);
    QObject::connect(m_site_customization_more, &QPushButton::clicked, this, [this] {
        if (m_site_customization_page.has_more && on_request_site_customizations)
            on_request_site_customizations(m_site_customization_page.offset + 32);
    });
    layout->addWidget(m_site_customization_more);

    // The permissions the user decided for the site, or the page asked for. The rows are made for each site shown.
    m_permission_rows = new QWidget(m_site_page);
    auto* permission_rows_layout = new QVBoxLayout(m_permission_rows);
    permission_rows_layout->setContentsMargins(0, 0, 0, 0);
    permission_rows_layout->setSpacing(0);
    layout->addWidget(m_permission_rows);

    // Whether media may play on its own.
    auto* autoplay_row = new QHBoxLayout;
    autoplay_row->setContentsMargins(10, 0, 10, 0);
    autoplay_row->setSpacing(10);
    m_autoplay_icon = create_icon(*m_site_page);
    autoplay_row->addWidget(m_autoplay_icon);
    auto* autoplay_label = new QLabel("Autoplay", m_site_page);
    autoplay_label->setFixedHeight(ROW_HEIGHT);
    autoplay_row->addWidget(autoplay_label, 1);
    m_autoplay_button = create_value_button(*m_site_page);
    QObject::connect(m_autoplay_button, &QPushButton::clicked, this, [this] {
        if (!m_site_specific_settings_available)
            return;
        auto const& autoplay = m_settings.autoplay_settings();
        auto site_policy = autoplay.site_filters.get(m_origin);
        QMenu menu(this);

        for (auto policy : { Web::HTML::AutoplayPolicy::AllowAudioAndVideo, Web::HTML::AutoplayPolicy::BlockAudio, Web::HTML::AutoplayPolicy::BlockAudioAndVideo }) {
            auto* action = menu.addAction(autoplay_policy_name(policy));
            action->setData(static_cast<int>(policy));
            action->setCheckable(true);
            action->setChecked(site_policy == policy);
        }

        auto* use_default = menu.addAction(qformatted("Default ({})", autoplay_policy_name(autoplay.policy)));
        use_default->setCheckable(true);
        use_default->setChecked(!site_policy.has_value());

        auto* chosen = menu.exec(m_autoplay_button->mapToGlobal(QPoint(0, m_autoplay_button->height())));
        if (chosen == use_default)
            m_settings.remove_autoplay_site_filter(m_origin);
        else if (chosen)
            m_settings.add_autoplay_site_filter(m_origin, static_cast<Web::HTML::AutoplayPolicy>(chosen->data().toInt()));

        update_autoplay();
    });
    autoplay_row->addWidget(m_autoplay_button);
    layout->addLayout(autoplay_row);

    add_separator(*m_site_page, *layout, 6, 6);

    // Whether pages on the site are darkened, overriding the default for every site.
    auto* force_dark_row = new QHBoxLayout;
    force_dark_row->setContentsMargins(10, 0, 10, 0);
    force_dark_row->setSpacing(10);
    m_force_dark_icon = create_icon(*m_site_page);
    force_dark_row->addWidget(m_force_dark_icon);
    auto* force_dark_label = new QLabel("Force dark mode", m_site_page);
    force_dark_label->setFixedHeight(ROW_HEIGHT);
    force_dark_row->addWidget(force_dark_label, 1);
    m_force_dark_switch = new PopoverSwitch(m_site_page);
    m_force_dark_switch->setAccessibleName("Force dark mode on this site");
    QObject::connect(m_force_dark_switch, &QCheckBox::toggled, this, [this](bool enabled) {
        if (m_site_specific_settings_available && !m_is_private && !m_host.is_empty())
            m_settings.set_force_dark_for_host(m_host, enabled);
    });
    force_dark_row->addWidget(m_force_dark_switch);
    layout->addLayout(force_dark_row);

    add_separator(*m_site_page, *layout, 6, 2);

    auto* links = new QHBoxLayout;
    links->setContentsMargins(4, 0, 4, 0);
    // What can be set for the site is reset to the defaults.
    m_reset_permissions_link = create_link(*m_site_page, "Reset permissions");
    QObject::connect(m_reset_permissions_link, &QPushButton::clicked, this, [this] {
        if (!m_site_specific_settings_available)
            return;
        m_settings.remove_autoplay_site_filter(m_origin);
        if (!m_is_private)
            m_settings.reset_host_setting(WebView::HostSetting::ForceDark, m_host);
        update_autoplay();
        if (on_reset_permissions)
            on_reset_permissions();
    });
    links->addWidget(m_reset_permissions_link);
    links->addStretch(1);
    auto* site_settings_link = create_link(*m_site_page, "All site settings");
    QObject::connect(site_settings_link, &QPushButton::clicked, this, [this] {
        close();
        if (on_open_all_site_settings)
            on_open_all_site_settings();
    });
    links->addWidget(site_settings_link);
    layout->addLayout(links);
    pages->addWidget(m_site_page_scroll_area);

    // What was blocked on the page.
    m_blocked_page = new QWidget(&card());
    auto* blocked_layout = new QVBoxLayout(m_blocked_page);
    blocked_layout->setContentsMargins(6, 8, 6, 8);
    blocked_layout->setSpacing(0);

    auto* blocked_heading = new QHBoxLayout;
    blocked_heading->setContentsMargins(4, 0, 10, 0);
    blocked_heading->setSpacing(4);
    m_back_button = new QToolButton(m_blocked_page);
    m_back_button->setObjectName("LadybirdPopoverIconButton");
    m_back_button->setAccessibleName("Back to site settings");
    m_back_button->setFixedSize(28, 28);
    m_back_button->setIconSize({ 14, 14 });
    QObject::connect(m_back_button, &QToolButton::clicked, this, [this] { show_blocked_resources(false); });
    blocked_heading->addWidget(m_back_button);
    auto* blocked_title = new QLabel("Blocked on this page", m_blocked_page);
    blocked_title->setObjectName("LadybirdSiteSettingsHost");
    blocked_title->setFixedHeight(32);
    blocked_heading->addWidget(blocked_title, 1);
    m_blocked_page_count = new QLabel(m_blocked_page);
    m_blocked_page_count->setObjectName("LadybirdSiteSettingsDetail");
    blocked_heading->addWidget(m_blocked_page_count);
    blocked_layout->addLayout(blocked_heading);
    blocked_layout->addSpacing(6);

    add_separator(*m_blocked_page, *blocked_layout, 0, 6);

    m_blocked_list = new QVBoxLayout;
    m_blocked_list->setContentsMargins(10, 0, 10, 0);
    m_blocked_list->setSpacing(0);
    blocked_layout->addLayout(m_blocked_list);

    add_separator(*m_blocked_page, *blocked_layout, 8, 6);

    auto* blocked_links = new QHBoxLayout;
    blocked_links->setContentsMargins(4, 2, 4, 0);
    auto* report_link = create_link(*m_blocked_page, "Report a broken site");
    QObject::connect(report_link, &QPushButton::clicked, this, [this] {
        close();
        if (on_report_broken_site)
            on_report_broken_site();
    });
    blocked_links->addWidget(report_link);
    blocked_links->addStretch(1);
    auto* filter_lists_link = create_link(*m_blocked_page, "Filter lists");
    QObject::connect(filter_lists_link, &QPushButton::clicked, this, [this] {
        close();
        if (on_open_filter_lists)
            on_open_filter_lists();
    });
    blocked_links->addWidget(filter_lists_link);
    blocked_layout->addLayout(blocked_links);
    pages->addWidget(m_blocked_page);
    m_blocked_page->hide();

    update_icons();
}

void SiteSettingsPopover::set_site(Site site)
{
    m_origin = site.origin.serialize();
    m_host = AK::move(site.host_for_settings);
    m_is_private = site.is_private;
    m_site_specific_settings_available = site.site_specific_settings_available;
    m_is_browser_page = site.is_browser_page;
    m_page_url = AK::move(site.page_url);
    m_site_customization_page = {};
    {
        QSignalBlocker scripts_blocker(m_scripts_site_gate);
        QSignalBlocker styles_blocker(m_styles_site_gate);
        m_scripts_site_gate->setChecked(false);
        m_styles_site_gate->setChecked(false);
    }
    m_scripts_site_gate->setEnabled(false);
    m_styles_site_gate->setEnabled(false);
    if (!m_site_specific_settings_available)
        m_site_customization_status->setText("Installed customizations are available on HTTP and HTTPS pages.");
    else if (m_page_url.is_empty())
        m_site_customization_status->setText("Open a web page to see installed customizations.");
    else
        m_site_customization_status->setText("Loading installed customizations…");
    m_site_customization_more->setVisible(false);
    while (auto* item = m_site_customization_layout->takeAt(0)) {
        if (auto* widget = item->widget()) {
            widget->hide();
            widget->deleteLater();
        }
        delete item;
    }
    content_settings_changed();
    m_host_label->setText(m_site_specific_settings_available ? qstring_from_ak_string(site.origin.host().serialize()) : (m_is_browser_page ? QStringLiteral("Browser page") : QStringLiteral("Page settings")));
    // Only HTTP pages receive a security warning; pages without a site origin have no connection to label.
    m_security_label->setText(m_site_specific_settings_available ? "Connection is not secure" : (m_is_browser_page ? "Site-specific controls are unavailable on browser pages." : "Site-specific controls are unavailable for this page."));
    m_security_label->setVisible(!m_site_specific_settings_available || site.origin.scheme() != "https"sv);

    m_favicon->setPixmap(site.favicon.isNull() ? create_chrome_icon(ChromeIcon::Globe, Theme::panel().muted).pixmap(QSize(16, 16), devicePixelRatioF()) : site.favicon.pixmap(QSize(16, 16), devicePixelRatioF()));

    if (m_site_specific_settings_available)
        set_permissions(site.permissions);
    else
        set_permissions({});
    update_autoplay();
    show_blocked_resources(false);
    set_content_blocking(site.content_blocking);
}

void SiteSettingsPopover::set_site_customizations(WebView::Customization::SiteHotlistPage const& page)
{
    // A late response for a different page must never replace the open site's rows.
    if (page.current_url != m_page_url)
        return;
    m_site_customization_page = page;
    QSignalBlocker scripts_blocker(m_scripts_site_gate);
    QSignalBlocker styles_blocker(m_styles_site_gate);
    m_scripts_site_gate->setChecked(page.scripts_globally_enabled);
    m_styles_site_gate->setChecked(page.styles_globally_enabled);
    bool has_valid_page = page.error.is_empty() && m_site_specific_settings_available;
    m_scripts_site_gate->setEnabled(has_valid_page && !m_is_private);
    m_styles_site_gate->setEnabled(has_valid_page && !m_is_private);
    auto private_gate_tooltip = m_is_private ? QStringLiteral("Global site gates are shared settings and cannot be changed from a private window.") : QString {};
    m_scripts_site_gate->setToolTip(private_gate_tooltip);
    m_styles_site_gate->setToolTip(private_gate_tooltip);

    while (auto* item = m_site_customization_layout->takeAt(0)) {
        if (auto* widget = item->widget()) {
            widget->hide();
            widget->deleteLater();
        }
        delete item;
    }
    if (!page.error.is_empty()) {
        m_site_customization_status->setText(qstring_from_ak_string(page.error));
        m_site_customization_more->setVisible(false);
        fit_to_page();
        return;
    }
    if (page.rows.is_empty()) {
        m_site_customization_status->setText(QStringLiteral("No installed userscripts or user styles."));
    } else {
        u64 matching_items = 0;
        u64 unavailable_previews = 0;
        for (auto const& item : page.rows) {
            matching_items += item.metadata_matches;
            unavailable_previews += item.metadata_preview_unavailable;
        }
        auto nonmatching_items = page.rows.size() - matching_items - unavailable_previews;
        auto summary = qformatted("{} {} match this page", matching_items, matching_items == 1 ? "item" : "items");
        if (nonmatching_items > 0)
            summary += QStringLiteral(" · ") + qformatted("{} without a match", nonmatching_items);
        if (unavailable_previews > 0)
            summary += QStringLiteral(" · ") + qformatted("{} preview unavailable", unavailable_previews);
        if (page.has_more)
            summary += QStringLiteral(" · more installed items");
        m_site_customization_status->setText(summary);
    }
    if (page.is_private)
        m_site_customization_status->setText(m_site_customization_status->text() + QStringLiteral(" · private-session settings are memory-only"));
    for (auto const& item : page.rows) {
        auto* row = new QWidget(m_site_customization_rows);
        auto* row_layout = new QHBoxLayout(row);
        row_layout->setContentsMargins(0, 0, 0, 0);
        row_layout->setSpacing(6);
        auto* detail = new QLabel(row);
        detail->setTextFormat(Qt::PlainText);
        detail->setWordWrap(true);
        auto kind = item.is_style ? QStringLiteral("Style") : QStringLiteral("Script");
        QString applicability;
        if (item.metadata_preview_unavailable)
            applicability = QStringLiteral("Metadata preview unavailable");
        else if (item.is_style)
            applicability = qformatted("{} of {} style sections match", item.matching_style_sections, item.total_style_sections);
        else
            applicability = item.metadata_matches ? QStringLiteral("Metadata matches this page") : QStringLiteral("No metadata match for this page");
        detail->setText(kind + QStringLiteral(" · ") + qstring_from_ak_string(item.name) + QStringLiteral("\n") + applicability + (item.enabled ? QString {} : QStringLiteral(" · disabled in manager")));
        row_layout->addWidget(detail, 1);
        auto* blocked = new PopoverCheckBox("Block", row);
        blocked->setAccessibleName(qformatted("Block {} on this site", qstring_from_ak_string(item.name)));
        blocked->setChecked(item.site_disabled);
        bool global_enabled = item.is_style ? page.styles_globally_enabled : page.scripts_globally_enabled;
        blocked->setEnabled(m_site_specific_settings_available && item.enabled && global_enabled && static_cast<bool>(on_set_site_customization_disabled));
        QObject::connect(blocked, &QCheckBox::toggled, this, [this, item](bool disabled) {
            if (on_set_site_customization_disabled)
                on_set_site_customization_disabled(item, disabled);
        });
        row_layout->addWidget(blocked);
        m_site_customization_layout->addWidget(row);
    }
    m_site_customization_more->setVisible(page.has_more);
    fit_to_page();
}

// A permission the user never decided and the page never asked for has no row.
void SiteSettingsPopover::set_permissions(Vector<WebView::SitePermissionRow> const& permissions)
{
    // The rows go once the event loop is back: a change made from a row's menu arrives from a button in that row.
    auto* rows_layout = m_permission_rows->layout();
    while (auto* item = rows_layout->takeAt(0)) {
        if (auto* widget = item->widget()) {
            widget->hide();
            widget->deleteLater();
        }
        delete item;
    }
    m_permissions.clear();
    m_has_decided_permissions = false;

    for (auto const& permission : permissions) {
        if (!permission.decision.has_value() && !permission.requested_by_page)
            continue;
        m_has_decided_permissions |= permission.decision.has_value();

        auto* row = new QWidget(m_permission_rows);
        auto* row_layout = new QHBoxLayout(row);
        row_layout->setContentsMargins(10, 0, 10, 0);
        row_layout->setSpacing(10);
        auto* icon = create_icon(*row);
        row_layout->addWidget(icon);
        auto* label = new QLabel(permission_label(permission.name), row);
        label->setFixedHeight(ROW_HEIGHT);
        row_layout->addWidget(label, 1);
        auto* button = create_value_button(*row);
        button->setObjectName(QStringLiteral("LadybirdSiteSettingsPermission-%1").arg(qstring_from_ak_string(Web::Permissions::to_string(permission.name))));
        button->setText(permission_decision_name(permission.decision));
        QObject::connect(button, &QPushButton::clicked, this, [this, button, name = permission.name, decision = permission.decision, one_time_grant_is_live = permission.one_time_grant_is_live] {
            QMenu menu(this);
            Vector<QAction*> actions;
            Vector<Optional<WebView::PermissionDecision>> choices;
            auto add_choice = [&](QString const& text, Optional<WebView::PermissionDecision> choice) {
                auto* action = menu.addAction(text);
                action->setCheckable(true);
                action->setChecked(choice == decision);
                actions.append(action);
                choices.append(choice);
            };
            add_choice("Allow", WebView::PermissionDecision::Allow);
            // A one-time grant can be kept while it lasts, but not given from here.
            if (one_time_grant_is_live)
                add_choice("Allow this time", WebView::PermissionDecision::AllowOnce);
            add_choice("Ask", {});
            add_choice("Block", WebView::PermissionDecision::Block);
            auto* chosen = menu.exec(button->mapToGlobal(QPoint(0, button->height())));
            if (auto index = actions.find_first_index(chosen); index.has_value() && on_permission_change)
                on_permission_change(name, choices[*index]);
        });
        row_layout->addWidget(button);
        rows_layout->addWidget(row);
        m_permissions.append({ .name = permission.name, .icon = icon, .button = button });
    }

    m_permission_rows->setVisible(!m_permissions.is_empty());
    update_icons();
    update_reset_link();
    fit_to_page();
}

void SiteSettingsPopover::set_content_blocking(WebView::ContentBlockingSnapshot const& blocking)
{
    QSignalBlocker blocker(m_content_blocking_switch);
    m_content_blocking_switch->setChecked(m_site_specific_settings_available && blocking.enabled());
    m_content_blocking_switch->setEnabled(m_site_specific_settings_available && blocking.can_toggle());
    if (!m_site_specific_settings_available) {
        m_content_blocking_status->setText(m_is_browser_page ? "Site-specific controls are unavailable on browser pages." : "This page has no site-specific controls.");
    } else {
        switch (blocking.state) {
        case WebView::ContentBlockingState::Unavailable:
            m_content_blocking_status->setText("Blocking controls are unavailable for this page.");
            break;
        case WebView::ContentBlockingState::Disabled:
            m_content_blocking_status->setText("Blocking is off globally. Turn it on in Settings to use element filters.");
            break;
        case WebView::ContentBlockingState::SiteDisabled:
            m_content_blocking_status->setText("Blocking is turned off for this site. Turn it on above to use element filters.");
            break;
        case WebView::ContentBlockingState::Enabled:
            m_content_blocking_status->setText("Saved filters apply to this site. Temporary hides last until this page reloads.");
            break;
        case WebView::ContentBlockingState::NoRules:
            m_content_blocking_status->setText("Blocking is on, but no filter rules are active yet.");
            break;
        }
    }

    // What was blocked is only listed while content blocking is on.
    auto count = qformatted("{}", blocking.blocked_resources.size());
    m_blocked_count->setText(count);
    m_blocked_page_count->setText(count);
    m_blocked_row->setVisible(m_site_specific_settings_available && blocking.enabled());
    auto show_element_controls = blocking.enabled() || !m_site_specific_settings_available;
    m_block_element_link->setVisible(show_element_controls);
    m_zap_element_link->setVisible(show_element_controls);
    m_block_element_link->setEnabled(m_site_specific_settings_available && blocking.enabled());
    m_zap_element_link->setEnabled(m_site_specific_settings_available && blocking.enabled());
    if (!blocking.enabled() || !m_site_specific_settings_available)
        show_blocked_resources(false);

    while (auto* item = m_blocked_list->takeAt(0)) {
        delete item->widget();
        delete item;
    }
    if (blocking.blocked_resources.is_empty()) {
        auto* empty = new QLabel("Nothing has been blocked on this page.", m_blocked_page);
        empty->setObjectName("LadybirdSiteSettingsDetail");
        empty->setFixedHeight(BLOCKED_RESOURCE_ROW_HEIGHT);
        m_blocked_list->addWidget(empty);
    }
    for (auto const& resource : blocking.blocked_resources) {
        auto* row = new QWidget(m_blocked_page);
        row->setFixedHeight(BLOCKED_RESOURCE_ROW_HEIGHT);
        auto* row_layout = new QHBoxLayout(row);
        row_layout->setContentsMargins(0, 0, 0, 0);
        row_layout->setSpacing(10);
        auto* host = new QLabel(row);
        host->setTextFormat(Qt::PlainText);
        host->setText(host->fontMetrics().elidedText(qstring_from_ak_string(resource.host), Qt::ElideRight, POPOVER_WIDTH - 120));
        row_layout->addWidget(host, 1);
        auto* kind = new QLabel(qstring_from_ak_string(resource.kind), row);
        kind->setObjectName("LadybirdSiteSettingsDetail");
        row_layout->addWidget(kind);
        m_blocked_list->addWidget(row);
    }
    fit_to_page();
}

void SiteSettingsPopover::show_blocked_resources(bool show)
{
    // NB: The page shown before is hidden first, so that the popover never has to fit both pages at once.
    (show ? m_site_page_scroll_area : m_blocked_page)->hide();
    (show ? m_blocked_page : m_site_page_scroll_area)->show();
    fit_to_page();
}

void SiteSettingsPopover::fit_to_page()
{
    // The Popover reserves 126px vertically for transparent shadow margins. Leave a little extra room for placement.
    auto* available_screen = parentWidget() ? parentWidget()->screen() : nullptr;
    if (!available_screen)
        available_screen = QGuiApplication::primaryScreen();
    int maximum_page_height = QWIDGETSIZE_MAX;
    if (available_screen) {
        constexpr int shadow_and_edge_space = 142;
        maximum_page_height = qMax(80, available_screen->availableGeometry().height() - shadow_and_edge_space);
        m_site_page_scroll_area->setMaximumHeight(maximum_page_height);
    }
    // Activate only the page container that is shown, so the hidden page cannot affect the card's requested height.
    if (!m_site_page_scroll_area->isHidden()) {
        m_site_page->layout()->activate();
        // QScrollArea's default size hint is smaller than its contents. Give the visible page its natural height
        // when it fits, capped to the screen so the single scroll area takes over on short displays or long lists.
        auto preferred_page_height = m_site_page->sizeHint().height();
        m_site_page_scroll_area->setMinimumHeight(qMin(preferred_page_height, maximum_page_height));
    } else {
        m_site_page_scroll_area->setMinimumHeight(0);
    }
    if (!m_blocked_page->isHidden())
        m_blocked_page->layout()->activate();
    card().layout()->activate();
    layout()->activate();
    adjustSize();
}

void SiteSettingsPopover::content_settings_changed()
{
    QSignalBlocker blocker(m_force_dark_switch);
    m_force_dark_switch->setChecked(m_site_specific_settings_available && m_settings.force_dark_for_host(m_host));
    m_force_dark_switch->setEnabled(m_site_specific_settings_available && !m_is_private && !m_host.is_empty());
    update_reset_link();
}

void SiteSettingsPopover::update_autoplay()
{
    auto const& autoplay = m_settings.autoplay_settings();
    auto name = autoplay_policy_name(autoplay.site_filters.get(m_origin).value_or(autoplay.policy));
    m_autoplay_button->setText(m_site_specific_settings_available ? name : QStringLiteral("Unavailable"));
    m_autoplay_button->setEnabled(m_site_specific_settings_available);
    m_autoplay_button->setIcon(create_chrome_icon(ChromeIcon::ChevronDown, Theme::panel().muted));
    update_reset_link();
}

// There is something to reset once the site has a decision of its own.
void SiteSettingsPopover::update_reset_link()
{
    if (!m_reset_permissions_link)
        return;
    auto const& autoplay = m_settings.autoplay_settings();
    auto has_force_dark_choice = m_site_specific_settings_available && !m_is_private && m_settings.content_settings().force_dark_per_host.contains(m_host);
    m_reset_permissions_link->setEnabled(m_site_specific_settings_available && (m_has_decided_permissions || autoplay.site_filters.contains(m_origin) || has_force_dark_choice));
}

void SiteSettingsPopover::update_chrome_style(QPalette const& palette)
{
    setPalette(palette);
    setStyleSheet(ChromeStyle::site_settings_popover_style_sheet(palette));
    // NB: The popover is kept for its tab, so its icons are drawn again in the colors of the current theme.
    update_icons();
}

void SiteSettingsPopover::update_icons()
{
    auto const& panel = Theme::panel();
    for (auto& permission : m_permissions) {
        permission.icon->setPixmap(create_chrome_icon(permission_icon(permission.name), panel.body).pixmap(QSize(16, 16), devicePixelRatioF()));
        permission.button->setIcon(create_chrome_icon(ChromeIcon::ChevronDown, panel.muted));
    }
    m_autoplay_icon->setPixmap(create_chrome_icon(ChromeIcon::Volume, panel.body).pixmap(QSize(16, 16), devicePixelRatioF()));
    m_force_dark_icon->setPixmap(create_chrome_icon(ChromeIcon::Moon, panel.body).pixmap(QSize(16, 16), devicePixelRatioF()));
    m_content_blocking_icon->setPixmap(create_chrome_icon(ChromeIcon::ContentBlocking, panel.body).pixmap(QSize(16, 16), devicePixelRatioF()));
    m_blocked_row_chevron->setPixmap(create_chrome_icon(ChromeIcon::Forward, panel.muted).pixmap(QSize(12, 12), devicePixelRatioF()));
    m_back_button->setIcon(create_chrome_icon(ChromeIcon::Back, panel.body));
}

}
