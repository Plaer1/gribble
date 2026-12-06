/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Function.h>
#include <AK/String.h>
#include <AK/Vector.h>
#include <QDate>
#include <QString>
#include <QHash>
#include <QIcon>
#include <LibWebView/Customization/SiteHotlist.h>
#include <UI/Qt/Popover.h>

class QComboBox;
class QLabel;
class QPushButton;
class QVBoxLayout;
class QHBoxLayout;

namespace Ladybird {

class SiteCustomizationsPopover final : public Popover {
public:
    AK_ALLOC_WITH_KMALLOC;

    explicit SiteCustomizationsPopover(QWidget* parent, QString settings_file = {});

    void set_site(String host, String url, bool is_private, bool site_supported, QIcon favicon = {});
    void set_page(WebView::Customization::SiteHotlistPage const&);
    void expect_page(u64 offset);
    void set_activity(u64 revision, String const& url, u32 executed_scripts, u32 active_styles, bool complete);
    void set_reload_required(bool, QString message = {});
    void update_chrome_style(QPalette const&);
    // Briefly pulses the Scripts or Styles column so a half-click on the split
    // icon visibly opens the matching side.
    void select_section(bool styles);

    Function<void(u64 offset)> on_request_page;
    // `enabled` is positive UI state; Tab performs the backend's disabled = !enabled mapping.
    Function<void(WebView::Customization::SiteHotlistRow const&, bool enabled)> on_set_item_enabled;
    Function<void(bool is_style, bool enabled)> on_set_site_enabled;
    enum class ManagerView {
        Scripts,
        Styles,
        All,
    };
    Function<void(ManagerView, Optional<String> installation_id, bool create)> on_open_manager;
    Function<void()> on_reload_page;

private:
    void rebuild_sections();
    void update_summary();
    void fit_to_page(bool rebuild_rows = true);
    enum class Layout { Tabs, Columns, OnPage };
    void set_layout_mode(Layout, bool persist = true);
    bool show_row(WebView::Customization::SiteHotlistRow const&) const;
    bool has_more_rows() const;
    void index_rows_from(size_t first);
    void reset_paging();

    String m_host;
    struct CachedSiteIcon {
        QIcon icon;
        QDate last_refresh;
        QHash<QString, u32> revisions;
    };
    QHash<QString, CachedSiteIcon> m_row_favicon_cache;
    QIcon m_current_site_favicon;
    String m_url;
    bool m_is_private { false };
    bool m_site_supported { false };
    u64 m_activity_revision { 0 };
    u32 m_executed_scripts { 0 };
    u32 m_active_styles { 0 };
    bool m_activity_complete { false };
    WebView::Customization::SiteHotlistPage m_page;
    Optional<u64> m_expected_page_offset;

    QLabel* m_favicon { nullptr };
    QLabel* m_host_label { nullptr };
    QLabel* m_activity_summary { nullptr };
    QLabel* m_status { nullptr };
    QLabel* m_reload_message { nullptr };
    PopoverSwitch* m_scripts_gate { nullptr };
    PopoverSwitch* m_styles_gate { nullptr };
    QWidget* m_scripts_section { nullptr };
    QWidget* m_styles_section { nullptr };
    QWidget* m_sections_container { nullptr };
    QHBoxLayout* m_sections_layout { nullptr };
    QWidget* m_on_page_section { nullptr };
    QVBoxLayout* m_on_page_rows { nullptr };
    QWidget* m_tabs_row { nullptr };
    QComboBox* m_layout_picker { nullptr };
    QPushButton* m_combined_manager { nullptr };
    QPushButton* m_scripts_tab_button { nullptr };
    QPushButton* m_styles_tab_button { nullptr };
    QVBoxLayout* m_scripts_rows { nullptr };
    QVBoxLayout* m_styles_rows { nullptr };
    QPushButton* m_previous_button { nullptr };
    QPushButton* m_next_button { nullptr };
    QPushButton* m_reload_button { nullptr };
    QWidget* m_reload_row { nullptr };
    QLabel* m_page_label { nullptr };
    size_t m_visible_row_offset { 0 };
    size_t m_visible_row_budget { 0 };
    size_t m_visible_row_count { 0 };
    Vector<size_t> m_filtered_rows;
    Vector<size_t> m_page_start_offsets;
    Optional<size_t> m_pending_visible_start;
    bool m_has_received_page { false };
    bool m_retry_page_request { false };
    Layout m_layout { Layout::Tabs };
    bool m_active_tab_is_styles { false };
    QString m_settings_file;
};

}
