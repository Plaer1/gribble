/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <UI/Qt/ChromeStyle.h>
#include <UI/Qt/Icon.h>
#include <UI/Qt/Menu.h>
#include <UI/Qt/SiteSettingsPopover.h>
#include <UI/Qt/StringUtils.h>
#include <UI/Qt/Theme.h>

#include <QFrame>
#include <QComboBox>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QVBoxLayout>

namespace Ladybird {

static constexpr int POPOVER_WIDTH = 344;
static constexpr int ROW_HEIGHT = 36;
// NB: The heading of a page without a site leaves its text the card's width less the card's border, the page's and the
//     heading's side margins, and the favicon and the space after it.
static constexpr int NO_SITE_TITLE_WIDTH = POPOVER_WIDTH - 2 * 1 - 2 * 6 - 2 * 10 - 28 - 10;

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

// A page's favicon for the heading of the popover, or a globe for a page without one.
static QPixmap heading_favicon_pixmap(QIcon const& favicon, QWidget const& widget)
{
    auto const& icon = favicon.isNull() ? create_chrome_icon(ChromeIcon::Globe, Theme::panel(widget).muted) : favicon;
    return icon.pixmap(QSize(16, 16), widget.devicePixelRatioF());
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
        return QObject::tr("Allow");
    case Web::HTML::AutoplayPolicy::BlockAudio:
        return QObject::tr("Block audio");
    case Web::HTML::AutoplayPolicy::BlockAudioAndVideo:
        return QObject::tr("Block");
    }
    VERIFY_NOT_REACHED();
}

static QString permission_label(Web::Permissions::PermissionName name)
{
    switch (name) {
    case Web::Permissions::PermissionName::Camera:
        return QObject::tr("Camera");
    case Web::Permissions::PermissionName::Geolocation:
        return QObject::tr("Location");
    case Web::Permissions::PermissionName::Microphone:
        return QObject::tr("Microphone");
    case Web::Permissions::PermissionName::Notifications:
        return QObject::tr("Notifications");
    }
    VERIFY_NOT_REACHED();
}

static ChromeIcon permission_icon(Web::Permissions::PermissionName name)
{
    switch (name) {
    case Web::Permissions::PermissionName::Camera:
        return ChromeIcon::Camera;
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
        return QObject::tr("Ask");
    switch (*decision) {
    case WebView::PermissionDecision::Allow:
        return QObject::tr("Allow");
    case WebView::PermissionDecision::AllowOnce:
        return QObject::tr("Allow this time");
    case WebView::PermissionDecision::Block:
        return QObject::tr("Block");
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
    setAccessibleName(QObject::tr("Site settings"));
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
    m_host_label->setMinimumWidth(0);
    m_host_label->setMaximumWidth(NO_SITE_TITLE_WIDTH);
    m_host_label->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    heading_text->addWidget(m_host_label);
    m_security_label = new QLabel(m_site_page);
    m_security_label->setObjectName("LadybirdSiteSettingsSecurity");
    m_security_label->setTextFormat(Qt::PlainText);
    m_security_label->setWordWrap(true);
    heading_text->addWidget(m_security_label);
    heading->addLayout(heading_text, 1);
    layout->addLayout(heading);

    add_separator(*m_site_page, *layout, 12, 6);

    m_permission_rows = new QWidget(m_site_page);
    m_permission_rows->setLayout(new QVBoxLayout(m_permission_rows));
    m_permission_rows->layout()->setContentsMargins(0, 0, 0, 0);
    m_permission_rows->layout()->setSpacing(0);
    layout->addWidget(m_permission_rows);

    auto* autoplay_row = new QHBoxLayout;
    autoplay_row->setContentsMargins(10, 0, 10, 0);
    autoplay_row->setSpacing(10);
    m_autoplay_icon = create_icon(*m_site_page);
    autoplay_row->addWidget(m_autoplay_icon);
    auto* autoplay_label = new QLabel(QObject::tr("Autoplay"), m_site_page);
    autoplay_label->setMinimumWidth(0);
    autoplay_row->addWidget(autoplay_label, 1);
    m_autoplay_button = new QPushButton(m_site_page);
    m_autoplay_button->setObjectName("LadybirdPopoverValueButton");
    m_autoplay_button->setCursor(Qt::PointingHandCursor);
    autoplay_row->addWidget(m_autoplay_button);
    QObject::connect(m_autoplay_button, &QPushButton::clicked, this, [this] {
        auto const& autoplay = m_settings.autoplay_settings();
        auto site_policy = autoplay.site_filters.get(m_origin);
        auto* menu = new QMenu(this);

        for (auto policy : { Web::HTML::AutoplayPolicy::AllowAudioAndVideo, Web::HTML::AutoplayPolicy::BlockAudio, Web::HTML::AutoplayPolicy::BlockAudioAndVideo }) {
            auto* action = menu->addAction(autoplay_policy_name(policy));
            action->setCheckable(true);
            action->setChecked(site_policy == policy);
            QObject::connect(action, &QAction::triggered, this, [this, policy] {
                m_settings.add_autoplay_site_filter(m_origin, policy);
                update_autoplay();
            });
        }

        auto* use_default = menu->addAction(ui_formatted("Default ({})", autoplay_policy_name(autoplay.policy)));
        use_default->setCheckable(true);
        use_default->setChecked(!site_policy.has_value());
        QObject::connect(use_default, &QAction::triggered, this, [this] {
            m_settings.remove_autoplay_site_filter(m_origin);
            update_autoplay();
        });

        show_value_menu(*menu, *m_autoplay_button);
    });
    layout->addLayout(autoplay_row);

    add_separator(*m_site_page, *layout, 6, 6);

    auto* links = new QVBoxLayout;
    links->setContentsMargins(4, 0, 4, 0);
    links->setSpacing(2);
    // What can be set for the site is reset to the defaults.
    m_reset_permissions_link = create_link(*m_site_page, QObject::tr("Reset permissions"));
    m_reset_permissions_link->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    QObject::connect(m_reset_permissions_link, &QPushButton::clicked, this, [this] {
        if (!m_site_specific_settings_available)
            return;
        m_settings.remove_autoplay_site_filter(m_origin);
        if (m_is_private)
            m_settings.reset_private_force_dark_for_host(m_host);
        else
            m_settings.reset_host_setting(WebView::HostSetting::ForceDark, m_host);
        update_autoplay();
        if (on_reset_permissions)
            on_reset_permissions();
    });
    links->addWidget(m_reset_permissions_link);
    auto* site_settings_link = create_link(*m_site_page, QObject::tr("All site settings"));
    site_settings_link->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    QObject::connect(site_settings_link, &QPushButton::clicked, this, [this] {
        close();
        if (on_open_all_site_settings)
            on_open_all_site_settings();
    });
    links->addWidget(site_settings_link);
    layout->addLayout(links);
    pages->addWidget(m_site_page_scroll_area);

    // What was blocked on the page.


    // A page that is not from a website.
    m_no_site_page = new QWidget(&card());
    auto* no_site_layout = new QVBoxLayout(m_no_site_page);
    no_site_layout->setContentsMargins(6, 14, 6, 8);
    no_site_layout->setSpacing(0);

    auto* no_site_heading = new QHBoxLayout;
    no_site_heading->setContentsMargins(10, 0, 10, 0);
    no_site_heading->setSpacing(10);
    m_no_site_favicon = new QLabel(m_no_site_page);
    m_no_site_favicon->setFixedSize(28, 28);
    m_no_site_favicon->setAlignment(Qt::AlignCenter);
    m_no_site_favicon->setObjectName("LadybirdSiteSettingsFavicon");
    no_site_heading->addWidget(m_no_site_favicon, 0, Qt::AlignTop);
    auto* no_site_text = new QVBoxLayout;
    no_site_text->setSpacing(2);
    m_no_site_title = new QLabel(m_no_site_page);
    m_no_site_title->setObjectName("LadybirdSiteSettingsHost");
    m_no_site_title->setTextFormat(Qt::PlainText);
    no_site_text->addWidget(m_no_site_title);
    m_no_site_explanation = new QLabel(m_no_site_page);
    m_no_site_explanation->setObjectName("LadybirdSiteSettingsDetail");
    m_no_site_explanation->setTextFormat(Qt::PlainText);
    m_no_site_explanation->setWordWrap(true);
    no_site_text->addWidget(m_no_site_explanation);
    no_site_heading->addLayout(no_site_text, 1);
    no_site_layout->addLayout(no_site_heading);

    add_separator(*m_no_site_page, *no_site_layout, 12, 2);

    auto* no_site_links = new QHBoxLayout;
    no_site_links->setContentsMargins(4, 0, 4, 0);
    no_site_links->addStretch(1);
    auto* no_site_settings_link = create_link(*m_no_site_page, QObject::tr("All site settings"));
    QObject::connect(no_site_settings_link, &QPushButton::clicked, this, [this] {
        close();
        if (on_open_all_site_settings)
            on_open_all_site_settings();
    });
    no_site_links->addWidget(no_site_settings_link);
    no_site_layout->addLayout(no_site_links);
    pages->addWidget(m_no_site_page);
    m_no_site_page->hide();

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
    content_settings_changed();
    auto host_text = qstring_from_ak_string(site.origin.host().serialize());
    m_host_label->setAccessibleName(host_text);
    m_host_label->setToolTip(host_text);
    m_host_label->setText(m_host_label->fontMetrics().elidedText(host_text, Qt::ElideLeft, NO_SITE_TITLE_WIDTH));
    // A secure connection is the norm, so only an insecure one is mentioned.
    m_security_label->setText(QObject::tr("Connection is not secure"));
    // NB: Loopback hosts are potentially trustworthy even over plain HTTP, as in the location bar.
    m_security_label->setVisible(site.origin.scheme() != "https"sv && !site.origin.host().is_loopback_or_localhost());

    m_favicon->setPixmap(heading_favicon_pixmap(site.favicon, *this));

    if (m_site_specific_settings_available)
        set_permissions(site.permissions);
    else
        set_permissions({});
    update_autoplay();
    m_no_site_page->hide();
    set_content_blocking(site.content_blocking);
}

void SiteSettingsPopover::set_page_without_site(QString const& title, QString const& explanation, QIcon const& favicon)
{
    // NB: A long title, such as the path of a file or one a sandboxed page chose, would widen the text past the card,
    //     so it is cut short. The style sheet sets the title's font once it is polished.
    m_no_site_title->ensurePolished();
    m_no_site_title->setText(m_no_site_title->fontMetrics().elidedText(title, Qt::ElideRight, NO_SITE_TITLE_WIDTH));
    m_no_site_explanation->setText(explanation);
    m_no_site_favicon->setPixmap(heading_favicon_pixmap(favicon, *this));

    // NB: The page shown before is hidden first, so that the popover never has to fit two pages at once.
    m_site_page->hide();
    m_no_site_page->show();
    fit_to_page();
}

// A permission the user never decided and the page never asked for has no row.
void SiteSettingsPopover::set_permissions(Vector<WebView::SitePermissionRow> const& permissions)
{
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
            auto* menu = new QMenu(this);
            auto add_choice = [&](QString const& text, Optional<WebView::PermissionDecision> choice) {
                auto* action = menu->addAction(text);
                action->setCheckable(true);
                action->setChecked(choice == decision);
                QObject::connect(action, &QAction::triggered, this, [this, name, choice] {
                    if (on_permission_change)
                        on_permission_change(name, choice);
                });
            };
            add_choice(QObject::tr("Allow"), WebView::PermissionDecision::Allow);
            // A one-time grant can be kept while it lasts, but not given from here.
            if (one_time_grant_is_live)
                add_choice(QObject::tr("Allow this time"), WebView::PermissionDecision::AllowOnce);
            add_choice(QObject::tr("Ask"), {});
            add_choice(QObject::tr("Block"), WebView::PermissionDecision::Block);
            show_value_menu(*menu, *button);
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
    // Content blocking lives in the shield chip's own popup now.
    (void)blocking;
}

void SiteSettingsPopover::show_blocked_resources(bool)
{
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
    card().layout()->activate();
    layout()->activate();
    adjustSize();
}

void SiteSettingsPopover::content_settings_changed()
{
    update_reset_link();
}

void SiteSettingsPopover::show_value_menu(QMenu& menu, QPushButton& button)
{
    replace_context_menu(m_value_menu, menu).popup(button.mapToGlobal(QPoint(0, button.height())));
}

void SiteSettingsPopover::update_autoplay()
{
    auto const& autoplay = m_settings.autoplay_settings();
    auto name = autoplay_policy_name(autoplay.site_filters.get(m_origin).value_or(autoplay.policy));
    m_autoplay_button->setText(m_site_specific_settings_available ? name : QObject::tr("Unavailable"));
    m_autoplay_button->setEnabled(m_site_specific_settings_available);
    m_autoplay_button->setIcon(create_chrome_icon(ChromeIcon::ChevronDown, Theme::panel(*this).muted));
    update_reset_link();
}

// There is something to reset once the site has a decision of its own.
void SiteSettingsPopover::update_reset_link()
{
    if (!m_reset_permissions_link)
        return;
    auto const& autoplay = m_settings.autoplay_settings();
    auto has_force_dark_choice = m_is_private ? m_settings.has_private_force_dark_for_host(m_host) : m_settings.content_settings().force_dark_per_host.contains(m_host);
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
    auto const& panel = Theme::panel(*this);
    for (auto& permission : m_permissions) {
        permission.icon->setPixmap(create_chrome_icon(permission_icon(permission.name), panel.body).pixmap(QSize(16, 16), devicePixelRatioF()));
        permission.button->setIcon(create_chrome_icon(ChromeIcon::ChevronDown, panel.muted));
    }
    m_autoplay_icon->setPixmap(create_chrome_icon(ChromeIcon::Volume, panel.body).pixmap(QSize(16, 16), devicePixelRatioF()));
}

}
