/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Function.h>
#include <AK/Optional.h>
#include <AK/String.h>
#include <AK/Vector.h>
#include <LibURL/Origin.h>
#include <LibWebCommon/Permissions/Permissions.h>
#include <LibWebView/ContentBlocking.h>
#include <LibWebView/PermissionManager.h>
#include <LibWebView/ViewImplementation.h>
#include <UI/Qt/Icon.h>
#include <UI/Qt/Popover.h>

#include <QPointer>

class QLabel;
class QMenu;
class QCheckBox;
class QComboBox;
class QScrollArea;
class QPushButton;
class QVBoxLayout;

namespace Ladybird {

// What Ladybird knows about the site a page is from, and the settings that apply to it.
class SiteSettingsPopover final : public Popover
    , public WebView::SettingsObserver {
public:
    AK_ALLOC_WITH_KMALLOC;

    explicit SiteSettingsPopover(QWidget* parent, WebView::Settings&);

    struct Site {
        URL::Origin origin;
        String host_for_settings;
        bool is_private { false };
        bool site_specific_settings_available { true };
        bool is_browser_page { false };
        String page_url;
        QIcon favicon;
        WebView::ContentBlockingSnapshot content_blocking;
        Vector<WebView::SitePermissionRow> permissions;
    };
    void set_site(Site);
    // Content blocking moved to the shield chip's popup.
    void set_content_blocking(WebView::ContentBlockingSnapshot const&);
    bool site_specific_settings_available() const { return m_site_specific_settings_available; }
    String const& site_origin_url() const { return m_origin; }
    void set_page_without_site(QString const& title, QString const& explanation, QIcon const& favicon);
    void set_permissions(Vector<WebView::SitePermissionRow> const&);
    void update_chrome_style(QPalette const&);

    // Changes one of the site's permissions, to the decision given, or back to asking when there is none.
    Function<void(Web::Permissions::PermissionName, Optional<WebView::PermissionDecision>)> on_permission_change;
    Function<void()> on_reset_permissions;
    Function<void()> on_open_all_site_settings;
    Function<void()> on_report_broken_site;
    Function<void()> on_open_filter_lists;
    Function<void()> on_open_site_customizations;

private:
    virtual void content_settings_changed() override;
    virtual void autoplay_settings_changed() override { update_autoplay(); }

    void show_value_menu(QMenu&, QPushButton&);
    void update_autoplay();
    void update_reset_link();
    void update_icons();
    void show_blocked_resources(bool);
    void fit_to_page();

    struct PermissionRow {
        Web::Permissions::PermissionName name;
        QLabel* icon { nullptr };
        QPushButton* button { nullptr };
    };

    WebView::Settings& m_settings;
    String m_origin;
    String m_host;
    String m_page_url;
    bool m_is_private { false };
    bool m_site_specific_settings_available { true };
    bool m_is_browser_page { false };
    QWidget* m_site_page { nullptr };
    QWidget* m_no_site_page { nullptr };
    QLabel* m_no_site_favicon { nullptr };
    QLabel* m_no_site_title { nullptr };
    QLabel* m_no_site_explanation { nullptr };
    QLabel* m_favicon { nullptr };
    QLabel* m_host_label { nullptr };
    QLabel* m_security_label { nullptr };
    QScrollArea* m_site_page_scroll_area { nullptr };
    QWidget* m_permission_rows { nullptr };
    Vector<PermissionRow> m_permissions;
    bool m_has_decided_permissions { false };
    QLabel* m_autoplay_icon { nullptr };
    QPushButton* m_autoplay_button { nullptr };
    QPointer<QMenu> m_value_menu;
    QPushButton* m_reset_permissions_link { nullptr };
};

}
