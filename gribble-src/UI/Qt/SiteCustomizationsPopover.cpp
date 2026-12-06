/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/StringView.h>
#include <AK/LexicalPath.h>
#include <UI/Qt/ChromeStyle.h>
#include <UI/Qt/Icon.h>
#include <UI/Qt/SiteCustomizationsPopover.h>
#include <UI/Qt/StringUtils.h>
#include <UI/Qt/Theme.h>
#include <LibWebView/Application.h>

#include <QComboBox>
#include <QFrame>
#include <QFontMetrics>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QScreen>
#include <QSettings>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QStyle>
#include <QToolButton>
#include <QVBoxLayout>

namespace Ladybird {

static constexpr int CUSTOMIZATIONS_POPOVER_WIDTH = 368;
static constexpr int CUSTOMIZATIONS_POPOVER_COLUMNS_WIDTH = 600;
static constexpr int CUSTOMIZATIONS_POPOVER_MAX_HEIGHT = 520;

static QString qstring_from_ak_string(String const& value)
{
    auto bytes = value.bytes_as_string_view();
    return QString::fromUtf8(bytes.characters_without_null_termination(), static_cast<qsizetype>(bytes.length()));
}

static QString site_customization_ui_settings_file()
{
    if (!WebView::Application::is_initialized())
        return {};
    auto path = LexicalPath::join(WebView::Application::profile().paths().config, "SiteCustomizationsUI.ini"sv).string();
    return QString::fromUtf8(path.characters(), static_cast<qsizetype>(path.length()));
}

static QPushButton* make_link(QWidget& parent, QString const& title)
{
    auto* button = new QPushButton(title, &parent);
    button->setObjectName("LadybirdPopoverLink");
    button->setCursor(Qt::PointingHandCursor);
    button->setAttribute(Qt::WA_LayoutUsesWidgetRect);
    return button;
}

static QString script_activity_label(String const& state)
{
    auto value = state.bytes_as_string_view();
    if (value == "pending"sv)
        return QStringLiteral("Waiting to run");
    if (value == "ran"sv)
        return QStringLiteral("Ran on this page");
    if (value == "failed"sv)
        return QStringLiteral("Failed on this page");
    if (value == "not-matched"sv)
        return QStringLiteral("Not run on this page");
    return QStringLiteral("Activity unavailable");
}

static QString style_activity_label(WebView::Customization::SiteHotlistRow const& item)
{
    if (item.style_active_here)
        return QStringLiteral("Applied to this page");
    if (item.style_activity_known)
        return QStringLiteral("Not applied to this page");
    if (item.metadata_preview_unavailable)
        return QStringLiteral("Style match unavailable");
    if (item.metadata_matches)
        return QStringLiteral("Matches this page");
    return QStringLiteral("Style state unavailable");
}

static bool is_relevant_customization(WebView::Customization::SiteHotlistRow const& item)
{
    if (!item.is_style)
        return item.metadata_matches || item.metadata_preview_unavailable || item.site_disabled || item.script_activity != "not-matched"sv;
    return item.metadata_matches || item.metadata_preview_unavailable || item.site_disabled || item.style_active_here;
}

bool SiteCustomizationsPopover::show_row(WebView::Customization::SiteHotlistRow const& item) const
{
    // Combined list: items that matter on this page, then anything that matches the site.
    if (item.is_style ? item.style_active_here : item.script_activity == "ran"sv)
        return true;
    return is_relevant_customization(item);
}

bool SiteCustomizationsPopover::has_more_rows() const
{
    return m_page.has_more || m_page.has_more_activity;
}

void SiteCustomizationsPopover::index_rows_from(size_t first)
{
    if (!first)
        m_filtered_rows.clear();
    for (size_t index = first; index < m_page.rows.size(); ++index) {
        if (show_row(m_page.rows[index]))
            m_filtered_rows.append(index);
    }
}

SiteCustomizationsPopover::SiteCustomizationsPopover(QWidget* parent, QString settings_file)
    : Popover(parent)
    , m_settings_file(settings_file.isEmpty() ? site_customization_ui_settings_file() : settings_file)
{
    setAccessibleName("Site scripts and user CSS");
    card().setObjectName("LadybirdSiteSettingsPopover");

    auto* outer = new QVBoxLayout(&card());
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);

    auto* header = new QWidget(&card());
    auto* header_layout = new QHBoxLayout(header);
    header_layout->setContentsMargins(16, 10, 16, 8);
    header_layout->setSpacing(10);
    m_favicon = new QLabel(header);
    m_favicon->setObjectName("LadybirdSiteSettingsFavicon");
    m_favicon->setFixedSize(24, 24);
    m_favicon->setAlignment(Qt::AlignCenter);
    header_layout->addWidget(m_favicon);
    auto* title_stack = new QVBoxLayout;
    title_stack->setSpacing(2);
    auto* title = new QLabel(QStringLiteral("Scripts and user CSS"), header);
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

    auto* summary_container = new QWidget(&card());
    auto* summary_layout = new QHBoxLayout(summary_container);
    summary_layout->setContentsMargins(16, 0, 16, 6);
    summary_layout->setSpacing(0);
    m_activity_summary = new QLabel(summary_container);
    m_activity_summary->setObjectName("LadybirdSiteSettingsDetail");
    m_activity_summary->setWordWrap(true);
    m_activity_summary->setMinimumWidth(0);
    m_activity_summary->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    summary_layout->addWidget(m_activity_summary);
    outer->addWidget(summary_container);

    m_reload_row = new QWidget(&card());
    auto* reload_layout = new QHBoxLayout(m_reload_row);
    reload_layout->setContentsMargins(12, 7, 12, 7);
    reload_layout->setSpacing(8);
    m_reload_message = new QLabel(m_reload_row);
    m_reload_message->setObjectName("LadybirdSiteSettingsDetail");
    m_reload_message->setWordWrap(true);
    reload_layout->addWidget(m_reload_message, 1);
    m_reload_button = new QPushButton(QStringLiteral("Reload"), m_reload_row);
    m_reload_button->setObjectName("LadybirdPopoverValueButton");
    m_reload_button->setCursor(Qt::PointingHandCursor);
    QObject::connect(m_reload_button, &QPushButton::clicked, this, [this] {
        close();
        if (on_reload_page)
            on_reload_page();
    });
    reload_layout->addWidget(m_reload_button);
    m_reload_row->hide();
    outer->addWidget(m_reload_row);

    auto* body = new QWidget(&card());
    auto* body_layout = new QVBoxLayout(body);
    body_layout->setContentsMargins(12, 0, 12, 4);
    body_layout->setSpacing(2);

    m_scripts_section = new QWidget(body);
    m_scripts_section->setObjectName("LadybirdSiteScriptsSection");
    m_styles_section = new QWidget(body);
    m_styles_section->setObjectName("LadybirdSiteStylesSection");
    auto make_section = [&](QWidget& section, QString const& heading, bool is_style, QVBoxLayout*& rows) {
        section.setAttribute(Qt::WA_StyledBackground, true);
        auto* layout = new QVBoxLayout(&section);
        layout->setContentsMargins(7, 6, 7, 6);
        layout->setSpacing(4);
        auto* header_row = new QHBoxLayout;
        header_row->setContentsMargins(0, 0, 0, 0);
        auto* section_title = new QLabel(heading, &section);
        section_title->setObjectName("LadybirdSiteCustomizationSectionTitle");
        section_title->setMinimumWidth(0);
        section_title->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        header_row->addWidget(section_title, 1);
        auto* new_button = make_link(section, QStringLiteral("New"));
        new_button->setObjectName("LadybirdSiteSectionAction");
        new_button->setAccessibleName(QStringLiteral("Create a new %1").arg(is_style ? QStringLiteral("user style") : QStringLiteral("user script")));
        QObject::connect(new_button, &QPushButton::clicked, this, [this, is_style] {
            close();
            if (on_open_manager)
                on_open_manager(is_style ? ManagerView::Styles : ManagerView::Scripts, {}, true);
        });
        header_row->addWidget(new_button);
        auto* manage_button = make_link(section, QStringLiteral("Manage"));
        manage_button->setObjectName("LadybirdSiteSectionAction");
        manage_button->setAccessibleName(QStringLiteral("Manage %1").arg(is_style ? QStringLiteral("user styles") : QStringLiteral("userscripts")));
        QObject::connect(manage_button, &QPushButton::clicked, this, [this, is_style] {
            close();
            if (on_open_manager)
                on_open_manager(is_style ? ManagerView::Styles : ManagerView::Scripts, {}, false);
        });
        header_row->addWidget(manage_button);
        layout->addLayout(header_row);

        auto* gate_row = new QHBoxLayout;
        gate_row->setContentsMargins(0, 2, 0, 2);
        auto* gate_label = new QLabel(is_style ? QStringLiteral("Allow user CSS on this site") : QStringLiteral("Allow scripts on this site"), &section);
        gate_label->setObjectName("LadybirdPopoverDetail");
        gate_label->setWordWrap(true);
        gate_label->setMinimumWidth(0);
        gate_label->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        gate_row->addWidget(gate_label, 1);
        auto* gate = new PopoverSwitch(&section);
        if (is_style)
            m_styles_gate = gate;
        else
            m_scripts_gate = gate;
        gate->setAccessibleName(is_style ? QStringLiteral("Allow user CSS on this site") : QStringLiteral("Allow userscripts on this site"));
        gate->setObjectName(is_style ? "LadybirdSiteStylesGate" : "LadybirdSiteScriptsGate");
        QObject::connect(gate, &QCheckBox::toggled, this, [this, is_style](bool enabled) {
            if (m_site_supported && !m_is_private && on_set_site_enabled)
                on_set_site_enabled(is_style, enabled);
        });
        gate_row->addWidget(gate);
        layout->addLayout(gate_row);
        rows = new QVBoxLayout;
        rows->setContentsMargins(0, 0, 0, 0);
        rows->setSpacing(2);
        layout->addLayout(rows);
    };
    make_section(*m_scripts_section, QStringLiteral("Scripts"), false, m_scripts_rows);
    make_section(*m_styles_section, QStringLiteral("User CSS"), true, m_styles_rows);
    m_on_page_section = new QWidget(body);
    m_on_page_section->setObjectName("LadybirdSiteOnPageSection");
    m_on_page_rows = new QVBoxLayout(m_on_page_section);
    m_on_page_rows->setContentsMargins(0, 2, 0, 0);
    m_on_page_rows->setSpacing(2);

    m_sections_container = new QWidget(body);
    m_sections_layout = new QHBoxLayout(m_sections_container);
    m_sections_layout->setContentsMargins(0, 0, 0, 0);
    m_sections_layout->setSpacing(8);
    m_sections_layout->addWidget(m_scripts_section, 1);
    m_sections_layout->addWidget(m_styles_section, 1);
    m_sections_layout->addWidget(m_on_page_section, 1);
    m_tabs_row = new QWidget(body);
    auto* tabs_layout = new QHBoxLayout(m_tabs_row);
    tabs_layout->setContentsMargins(0, 0, 0, 2);
    tabs_layout->setSpacing(4);
    m_scripts_tab_button = make_link(*m_tabs_row, QStringLiteral("Scripts"));
    m_styles_tab_button = make_link(*m_tabs_row, QStringLiteral("User CSS"));
    m_scripts_tab_button->setObjectName("LadybirdSiteCustomizationTab");
    m_styles_tab_button->setObjectName("LadybirdSiteCustomizationTab");
    m_scripts_tab_button->setAccessibleName(QStringLiteral("Show scripts tab"));
    m_styles_tab_button->setAccessibleName(QStringLiteral("Show user CSS tab"));
    QObject::connect(m_scripts_tab_button, &QPushButton::clicked, this, [this] { select_section(false); });
    QObject::connect(m_styles_tab_button, &QPushButton::clicked, this, [this] { select_section(true); });
    tabs_layout->addWidget(m_scripts_tab_button);
    tabs_layout->addWidget(m_styles_tab_button);
    tabs_layout->addStretch(1);
    body_layout->addWidget(m_tabs_row);
    body_layout->addWidget(m_sections_container);
    m_status = new QLabel(body);
    m_status->setObjectName("LadybirdSiteSettingsDetail");
    m_status->setWordWrap(true);
    m_status->setContentsMargins(2, 4, 2, 4);
    body_layout->addWidget(m_status);
    auto* paging = new QWidget(body);
    auto* paging_layout = new QHBoxLayout(paging);
    paging_layout->setContentsMargins(0, 0, 0, 0);
    paging_layout->setSpacing(4);
    m_previous_button = make_link(*paging, QStringLiteral("Previous"));
    m_previous_button->setAccessibleName(QStringLiteral("Show previous matching customization"));
    m_previous_button->setEnabled(false);
    m_previous_button->setVisible(false);
    QObject::connect(m_previous_button, &QPushButton::clicked, this, [this] {
        if (m_page_start_offsets.size() <= 1)
            return;
        m_page_start_offsets.take_last();
        m_visible_row_offset = m_page_start_offsets.last();
        m_visible_row_budget = 0;
        fit_to_page();
    });
    paging_layout->addWidget(m_previous_button);
    m_page_label = new QLabel(paging);
    m_page_label->setObjectName("LadybirdSiteSettingsDetail");
    m_page_label->setAlignment(Qt::AlignCenter);
    paging_layout->addWidget(m_page_label, 1);
    m_next_button = make_link(*paging, QStringLiteral("Next"));
    m_next_button->setAccessibleName(QStringLiteral("Show next matching customization"));
    m_next_button->setVisible(false);
    QObject::connect(m_next_button, &QPushButton::clicked, this, [this] {
        if (m_retry_page_request) {
            m_pending_visible_start.clear();
            m_expected_page_offset = 0;
            m_next_button->setEnabled(false);
            m_previous_button->setEnabled(false);
            if (on_request_page)
                on_request_page(0);
            return;
        }
        auto next_visible_start = m_visible_row_offset + m_visible_row_count;
        if (next_visible_start < m_filtered_rows.size()) {
            m_visible_row_offset = next_visible_start;
            m_page_start_offsets.append(next_visible_start);
            m_visible_row_budget = 0;
            fit_to_page();
            return;
        }
        if (has_more_rows() && on_request_page) {
            if (!m_pending_visible_start.has_value())
                m_pending_visible_start = next_visible_start;
            m_expected_page_offset = m_page.next_offset;
            m_next_button->setEnabled(false);
            m_previous_button->setEnabled(false);
            on_request_page(m_page.next_offset);
        }
    });
    paging_layout->addWidget(m_next_button);
    body_layout->addWidget(paging);
    m_combined_manager = make_link(*body, QStringLiteral("Manage scripts and styles"));
    m_combined_manager->setObjectName("LadybirdSiteSectionAction");
    QObject::connect(m_combined_manager, &QPushButton::clicked, this, [this] {
        close();
        if (on_open_manager)
            on_open_manager(ManagerView::All, {}, false);
    });
    body_layout->addWidget(m_combined_manager, 0, Qt::AlignRight);
    outer->addWidget(body);

    set_site({}, {}, false, false);
}

void SiteCustomizationsPopover::reset_paging()
{
    m_visible_row_offset = 0;
    m_page_start_offsets.clear();
    m_page_start_offsets.append(0);
    m_pending_visible_start.clear();
}

void SiteCustomizationsPopover::set_layout_mode(Layout mode, bool persist)
{
    (void)persist;
    // Only the combined list: tabs and columns were noise for a flyout of a handful of items.
    m_layout = Layout::OnPage;
    (void)mode;
    if (m_sections_layout)
        m_sections_layout->setDirection(QBoxLayout::TopToBottom);
    if (m_scripts_section)
        m_scripts_section->hide();
    if (m_styles_section)
        m_styles_section->hide();
    if (m_on_page_section)
        m_on_page_section->show();
    if (m_tabs_row)
        m_tabs_row->hide();
    if (m_combined_manager)
        m_combined_manager->show();
    reset_paging();
    index_rows_from(0);
    fit_to_page();
}

void SiteCustomizationsPopover::set_site(String host, String url, bool is_private, bool site_supported, QIcon favicon)
{
    m_host = AK::move(host);
    m_url = AK::move(url);
    m_is_private = is_private;
    m_site_supported = site_supported;
    m_favicon->setPixmap(favicon.isNull() ? create_chrome_icon(ChromeIcon::Globe, Theme::panel().muted).pixmap(QSize(16, 16), devicePixelRatioF()) : favicon.pixmap(QSize(16, 16), devicePixelRatioF()));
    m_current_site_favicon = AK::move(favicon);
    m_host_label->setText(m_host.is_empty() ? QStringLiteral("This page") : qstring_from_ak_string(m_host));
    m_executed_scripts = 0;
    m_active_styles = 0;
    m_activity_complete = false;
    m_activity_revision = 0;
    m_page = {};
    m_expected_page_offset.clear();
    m_has_received_page = false;
    m_retry_page_request = false;
    m_scripts_gate->setEnabled(false);
    m_styles_gate->setEnabled(false);
    m_reload_row->hide();
    update_summary();
    set_layout_mode(Layout::OnPage, false);
}

void SiteCustomizationsPopover::expect_page(u64 offset)
{
    m_expected_page_offset = offset;
    if (m_next_button)
        m_next_button->setEnabled(false);
    if (m_previous_button)
        m_previous_button->setEnabled(false);
}

void SiteCustomizationsPopover::set_activity(u64 revision, String const& url, u32 executed_scripts, u32 active_styles, bool complete)
{
    if (url != m_url || revision < m_activity_revision)
        return;
    m_activity_revision = revision;
    m_executed_scripts = executed_scripts;
    m_active_styles = active_styles;
    m_activity_complete = complete;
    update_summary();
    fit_to_page(false);
}

void SiteCustomizationsPopover::set_page(WebView::Customization::SiteHotlistPage const& page)
{
    if (page.current_url != m_url)
        return;
    if (!m_expected_page_offset.has_value() || page.offset != m_expected_page_offset.value())
        return;
    m_expected_page_offset.clear();
    if (!page.error.is_empty()) {
        // Error replies may carry revision zero. Keep the last good rows/counts, rebuild
        // controls from them to roll back optimistic switches, and expose an explicit retry.
        m_retry_page_request = true;
        m_page.error = page.error;
        m_pending_visible_start.clear();
        if (m_scripts_gate)
            m_scripts_gate->setEnabled(false);
        if (m_styles_gate)
            m_styles_gate->setEnabled(false);
        m_status->setText(qstring_from_ak_string(page.error));
        m_status->setVisible(true);
        fit_to_page();
        return;
    }
    if (page.activity_revision < m_activity_revision) {
        fit_to_page();
        return;
    }
    m_retry_page_request = false;
    if (page.offset > 0 && page.activity_revision != m_page.activity_revision) {
        // Activity changed while the user paged through a bounded candidate scan. Restart the
        // cursor so rows from different active-document snapshots are never mixed.
        m_status->setText(QStringLiteral("Refreshing current-page matches…"));
        m_status->setVisible(true);
        m_pending_visible_start.clear();
        m_expected_page_offset = 0;
        m_next_button->setEnabled(false);
        m_previous_button->setEnabled(false);
        if (on_request_page)
            on_request_page(0);
        return;
    }
    if (!m_is_private && !m_host.is_empty()) {
        auto& cached = m_row_favicon_cache[qstring_from_ak_string(m_host)];
        bool item_updated = false;
        for (auto const& row : page.rows) {
            auto key = qstring_from_ak_string(row.installation_incarnation);
            auto revision = cached.revisions.constFind(key);
            item_updated |= revision != cached.revisions.constEnd() && *revision != row.active_revision;
            cached.revisions.insert(key, row.active_revision);
        }
        auto today = QDate::currentDate();
        if (!m_current_site_favicon.isNull() && (cached.icon.isNull() || (item_updated && today > cached.last_refresh))) {
            cached.icon = m_current_site_favicon;
            cached.last_refresh = today;
        }
    }
    m_has_received_page = true;
    if (page.offset == 0) {
        reset_paging();
        m_page = page;
        index_rows_from(0);
    } else {
        // The backend cursor spans prioritized active rows and generic candidates; consumed
        // candidates can outnumber returned rows. Append only the requested cursor page.
        auto first = m_page.rows.size();
        for (auto const& row : page.rows)
            m_page.rows.append(row);
        index_rows_from(first);
        m_page.offset = page.offset;
        m_page.next_offset = page.next_offset;
        m_page.has_more = page.has_more;
        m_page.has_more_activity = page.has_more_activity;
        m_page.error = page.error;
        m_page.scripts_globally_enabled = page.scripts_globally_enabled;
        m_page.styles_globally_enabled = page.styles_globally_enabled;
        m_page.activity_revision = page.activity_revision;
        m_page.activity_complete = page.activity_complete;
        m_page.executed_script_count = page.executed_script_count;
        m_page.active_style_count = page.active_style_count;
        if (m_pending_visible_start.has_value()) {
            auto pending_start = m_pending_visible_start.value();
            if (m_filtered_rows.size() > pending_start) {
                m_visible_row_offset = pending_start;
                m_visible_row_budget = 0;
                if (m_page_start_offsets.is_empty() || m_page_start_offsets.last() != pending_start)
                    m_page_start_offsets.append(pending_start);
                m_pending_visible_start.clear();
            } else if (!has_more_rows()) {
                m_pending_visible_start.clear();
            }
        }
    }
    m_activity_revision = page.activity_revision;
    m_executed_scripts = page.executed_script_count;
    m_active_styles = page.active_style_count;
    m_activity_complete = page.activity_complete;

    if (m_scripts_gate) {
        QSignalBlocker blocker(m_scripts_gate);
        m_scripts_gate->setChecked(page.scripts_globally_enabled);
        m_scripts_gate->setEnabled(m_site_supported && !m_is_private && page.error.is_empty());
        m_scripts_gate->setToolTip(m_is_private ? QStringLiteral("Global site gates are shared settings and cannot be changed in a private window.") : QString {});
    }
    if (m_styles_gate) {
        QSignalBlocker blocker(m_styles_gate);
        m_styles_gate->setChecked(page.styles_globally_enabled);
        m_styles_gate->setEnabled(m_site_supported && !m_is_private && page.error.is_empty());
        m_styles_gate->setToolTip(m_is_private ? QStringLiteral("Global site gates are shared settings and cannot be changed in a private window.") : QString {});
    }

    update_summary();
    fit_to_page();
}

void SiteCustomizationsPopover::set_reload_required(bool required, QString message)
{
    m_reload_row->setVisible(required);
    m_reload_message->setText(message.isEmpty() ? QStringLiteral("Changes to active items take effect after a reload.") : message);
    fit_to_page(false);
}

void SiteCustomizationsPopover::rebuild_sections()
{
    auto clear_rows = [](QVBoxLayout* layout) {
        while (auto* item = layout->takeAt(0)) {
            if (auto* widget = item->widget()) {
                widget->hide();
                widget->deleteLater();
            }
            delete item;
        }
    };
    clear_rows(m_scripts_rows);
    clear_rows(m_styles_rows);
    clear_rows(m_on_page_rows);

    m_visible_row_count = 0;
    for (size_t index = m_visible_row_offset; index < m_filtered_rows.size() && m_visible_row_count < m_visible_row_budget; ++index) {
        auto const& item = m_page.rows[m_filtered_rows[index]];
        bool is_script = !item.is_style;
        auto* rows = m_layout == Layout::OnPage ? m_on_page_rows : is_script ? m_scripts_rows : m_styles_rows;
        auto* row = new QWidget(rows->parentWidget());
        row->setProperty("kind", is_script ? "script" : "style");
        row->setObjectName("LadybirdSiteCustomizationRow");
        row->setAttribute(Qt::WA_StyledBackground, true);
        row->setProperty("siteCustomizationId", qstring_from_ak_string(item.installation_id));
        auto* row_layout = new QHBoxLayout(row);
        row_layout->setContentsMargins(7, 4, 5, 4);
        row_layout->setSpacing(5);
        auto* site_icon = new QLabel(row);
        site_icon->setObjectName("LadybirdSiteCustomizationSiteIcon");
        site_icon->setFixedSize(16, 16);
        site_icon->setAlignment(Qt::AlignCenter);
        auto site_key = m_host.is_empty() ? QStringLiteral("(this page)") : qstring_from_ak_string(m_host);
        auto cached = m_row_favicon_cache.constFind(site_key);
        auto icon = m_is_private ? m_current_site_favicon : cached == m_row_favicon_cache.constEnd() ? QIcon {} : cached->icon;
        if (icon.isNull())
            icon = create_chrome_icon(ChromeIcon::Globe, Theme::panel().muted);
        site_icon->setPixmap(icon.pixmap(QSize(16, 16), devicePixelRatioF()));
        site_icon->setToolTip(site_key);
        site_icon->setAccessibleName(QStringLiteral("Site: %1").arg(site_key));
        row_layout->addWidget(site_icon, 0, Qt::AlignVCenter);
        auto* kind_icon = new QLabel(row);
        kind_icon->setObjectName("LadybirdSiteCustomizationKindIcon");
        kind_icon->setFixedSize(16, 16);
        kind_icon->setAlignment(Qt::AlignCenter);
        kind_icon->setPixmap(create_chrome_icon(is_script ? ChromeIcon::UserScript : ChromeIcon::UserStyle, Theme::panel().body).pixmap(QSize(16, 16), devicePixelRatioF()));
        kind_icon->setToolTip(is_script ? QStringLiteral("User script") : QStringLiteral("User style"));
        kind_icon->setAccessibleName(is_script ? QStringLiteral("User script") : QStringLiteral("User style"));
        row_layout->addWidget(kind_icon, 0, Qt::AlignVCenter);
        auto* detail_stack = new QVBoxLayout;
        detail_stack->setContentsMargins(0, 0, 0, 0);
        detail_stack->setSpacing(0);
        auto* title = new QLabel(row);
        title->setObjectName("LadybirdSiteCustomizationTitle");
        title->setTextFormat(Qt::PlainText);
        title->setWordWrap(true);
        title->setMinimumWidth(0);
        title->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        auto* detail = new QLabel(row);
        detail->setObjectName("LadybirdSiteSettingsDetail");
        // Names can be long, and the browser font may be substantially wider than the
        // system font. Wrap them inside the bounded flyout instead of clipping at the
        // switch/edit controls or introducing a scrollbar.
        detail->setWordWrap(true);
        detail->setMinimumWidth(0);
        detail->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        auto name = qstring_from_ak_string(item.name);
        auto status = is_script
            ? (item.metadata_preview_unavailable && item.script_activity == "not-matched"sv ? QStringLiteral("Match unavailable") : script_activity_label(item.script_activity))
            : style_activity_label(item);
        if (item.site_disabled)
            status = QStringLiteral("Disabled for this site");
        else if (!item.enabled)
            status = QStringLiteral("Off in manager");
        else if (is_script && !m_page.scripts_globally_enabled)
            status = QStringLiteral("Scripts are off for this site");
        else if (!is_script && !m_page.styles_globally_enabled)
            status = QStringLiteral("User CSS is off for this site");
        title->setText(name);
        title->setToolTip(name);
        {
            auto activity = is_script ? QStringLiteral("Script") : QStringLiteral("User style");
            status = item.site_disabled || !item.enabled || !(is_script ? m_page.scripts_globally_enabled : m_page.styles_globally_enabled)
                ? activity + QStringLiteral(" · ") + status
                : activity;
        }
        detail->setText(status);
        detail->setToolTip(status);
        detail_stack->addWidget(title);
        detail_stack->addWidget(detail);
        row_layout->addLayout(detail_stack, 1);

        auto* enabled = new PopoverSwitch(row);
        enabled->setAccessibleName(QStringLiteral("Enable %1 for this site").arg(name));
        bool global_enabled = is_script ? m_page.scripts_globally_enabled : m_page.styles_globally_enabled;
        enabled->setChecked(item.enabled && global_enabled && !item.site_disabled);
        enabled->setEnabled(m_site_supported && item.enabled && global_enabled && m_page.error.is_empty() && !m_retry_page_request);
        enabled->setToolTip(item.site_disabled ? QStringLiteral("Disabled for this site") : !item.enabled ? QStringLiteral("This item is off in the manager") : !global_enabled ? QStringLiteral("All items of this kind are off for this site") : QStringLiteral("Enabled for this site"));
        QObject::connect(enabled, &QCheckBox::toggled, this, [this, item](bool is_enabled) {
            bool script_already_ran = !item.is_style && item.script_activity == "ran"sv;
            if (!is_enabled && script_already_ran)
                set_reload_required(true, QStringLiteral("This script has already changed the current page. Reload to remove its changes."));
            if (on_set_item_enabled)
                on_set_item_enabled(item, is_enabled);
        });
        row_layout->addWidget(enabled);

        auto* edit = make_link(*row, QStringLiteral("Edit"));
        edit->setAccessibleName(QStringLiteral("Open %1 manager for %2").arg(is_script ? QStringLiteral("userscript") : QStringLiteral("user style"), name));
        QObject::connect(edit, &QPushButton::clicked, this, [this, is_script, item] {
            close();
            if (on_open_manager)
                on_open_manager(is_script ? ManagerView::Scripts : ManagerView::Styles, item.installation_id, false);
        });
        row_layout->addWidget(edit);
        rows->addWidget(row);
        row->show();
        ++m_visible_row_count;
    }

    auto status_text = QString {};
    if (!m_page.error.is_empty())
        status_text = qstring_from_ak_string(m_page.error);
    else if (!m_site_supported)
        status_text = QStringLiteral("Scripts and user CSS are available on HTTP and HTTPS pages.");
    else if (!m_has_received_page)
        status_text = QStringLiteral("Loading matching items…");
    else if (m_filtered_rows.is_empty() && !has_more_rows()) {
        status_text = m_activity_complete ? QStringLiteral("No scripts ran or styles applied on this page.") : QStringLiteral("No matching scripts or user styles yet.");
    } else if (m_visible_row_offset >= m_filtered_rows.size() && has_more_rows())
        status_text = QStringLiteral("Checking more installed items…");
    m_status->setText(status_text);
    m_status->setVisible(!status_text.isEmpty());

    auto has_previous = m_page_start_offsets.size() > 1;
    auto next_visible_start = m_visible_row_offset + m_visible_row_count;
    auto has_next = next_visible_start < m_filtered_rows.size() || has_more_rows() || m_retry_page_request;
    m_previous_button->setVisible(has_previous);
    m_previous_button->setEnabled(has_previous && !m_expected_page_offset.has_value());
    m_next_button->setVisible(has_next);
    m_next_button->setText(m_retry_page_request ? QStringLiteral("Retry") : QStringLiteral("Next"));
    m_next_button->setEnabled(has_next && !m_expected_page_offset.has_value());
    bool show_page_index = m_filtered_rows.size() > m_visible_row_count || has_more_rows() || has_previous;
    if (m_visible_row_count > 0) {
        auto first_index = m_visible_row_offset + 1;
        auto last_index = m_visible_row_offset + m_visible_row_count;
        auto page_text = first_index == last_index
            ? QStringLiteral("Item %1").arg(static_cast<qulonglong>(first_index))
            : QStringLiteral("Items %1–%2").arg(static_cast<qulonglong>(first_index)).arg(static_cast<qulonglong>(last_index));
        if (!has_more_rows())
            page_text += QStringLiteral(" of %1").arg(static_cast<qulonglong>(m_filtered_rows.size()));
        m_page_label->setText(page_text);
    } else {
        m_page_label->clear();
    }
    m_page_label->setVisible(show_page_index);
}

void SiteCustomizationsPopover::update_summary()
{
    auto script_summary = QStringLiteral("%1 %2 ran").arg(m_executed_scripts).arg(m_executed_scripts == 1 ? QStringLiteral("script") : QStringLiteral("scripts"));
    auto style_summary = QStringLiteral("%1 %2 applied").arg(m_active_styles).arg(m_active_styles == 1 ? QStringLiteral("style") : QStringLiteral("styles"));
    m_activity_summary->setText(m_activity_complete
            ? script_summary + QStringLiteral(" · ") + style_summary
            : QStringLiteral("At least ") + script_summary + QStringLiteral(" · ") + style_summary + QStringLiteral(" · Some activity is unavailable"));
}

void SiteCustomizationsPopover::fit_to_page(bool rebuild_rows)
{
    auto* host_window = parentWidget() ? parentWidget()->window() : nullptr;
    auto host_rect = host_window
        ? QRect(host_window->mapToGlobal(host_window->rect().topLeft()), host_window->size())
        : QRect {};
    auto* screen = host_window ? QGuiApplication::screenAt(host_rect.center()) : nullptr;
    if (!screen && host_window)
        screen = host_window->screen();
    if (!screen)
        screen = QGuiApplication::primaryScreen();

    auto available = screen ? screen->availableGeometry() : QRect {};
    if (host_rect.isValid()) {
        auto bounded = available.intersected(host_rect);
        if (!bounded.isEmpty())
            available = bounded;
    }
    auto shadow_margins = layout() ? layout()->contentsMargins() : QMargins {};
    auto configured_font_scale = static_cast<qreal>(ChromeStyle::font_size_metric(13)) / 13.0;
    auto system_font_height = max(1, QFontMetrics(QGuiApplication::font()).height());
    auto current_font_scale = static_cast<qreal>(fontMetrics().height()) / system_font_height;
    auto font_scale = max(configured_font_scale, current_font_scale);
    auto desired_width = qRound((m_layout == Layout::Columns ? CUSTOMIZATIONS_POPOVER_COLUMNS_WIDTH : CUSTOMIZATIONS_POPOVER_WIDTH) * max(1.0, font_scale));
    auto maximum_width = available.isEmpty()
        ? desired_width
        : max(1, available.width() - shadow_margins.left() - shadow_margins.right() - 16);
    desired_width = min(desired_width, maximum_width);
    auto maximum_height = available.isEmpty()
        ? CUSTOMIZATIONS_POPOVER_MAX_HEIGHT
        : min(CUSTOMIZATIONS_POPOVER_MAX_HEIGHT, max(1, available.height() - shadow_margins.top() - shadow_margins.bottom() - 24));
    card().setFixedWidth(desired_width);
    card().setMinimumHeight(0);
    card().setMaximumHeight(QWIDGETSIZE_MAX);
    card().resize(desired_width, max(1, card().height()));

    auto rows_remaining = m_filtered_rows.size() - min(m_visible_row_offset, m_filtered_rows.size());
    // Each row always contains a name line and a status line. Use the actual styled
    // detail-label metrics as a conservative lower bound so a large cursor cache
    // cannot trigger one QWidget rebuild per row during fitting.
    QLabel row_height_probe(&card());
    row_height_probe.setObjectName("LadybirdSiteSettingsDetail");
    row_height_probe.setWordWrap(true);
    row_height_probe.setText(QStringLiteral("M\nM"));
    row_height_probe.ensurePolished();
    auto minimum_row_height = max(1, 2 * QFontMetrics(row_height_probe.font()).height() + 2);
    auto maximum_row_budget = max(1, maximum_height / minimum_row_height);
    auto safe_row_budget = min(rows_remaining, static_cast<size_t>(maximum_row_budget));
    auto budget = rebuild_rows ? safe_row_budget : m_visible_row_count;
    auto needs_rebuild = rebuild_rows;
    int natural_height = 0;
    auto* card_layout = card().layout();
    while (true) {
        if (needs_rebuild) {
            m_visible_row_budget = budget;
            rebuild_sections();
            needs_rebuild = false;
        }
        if (card_layout) {
            card_layout->invalidate();
            card_layout->activate();
            auto width = card().contentsRect().width();
            auto layout_height = card_layout->totalHeightForWidth(width);
            if (layout_height < 0)
                layout_height = card_layout->totalSizeHint().height();
            natural_height = layout_height + card().contentsMargins().top() + card().contentsMargins().bottom();
        } else {
            natural_height = card().sizeHint().height();
        }
        if (natural_height <= maximum_height || budget <= 1)
            break;
        --budget;
        needs_rebuild = true;
    }

    // If the fixed header and one wrapped row cannot fit even after all optional rows
    // have been paged away, keep the content's natural size instead of clipping controls.
    card().setFixedHeight(natural_height);
    adjustSize();
}

void SiteCustomizationsPopover::update_chrome_style(QPalette const& palette)
{
    setPalette(palette);
    setStyleSheet(ChromeStyle::site_settings_popover_style_sheet(palette));
    m_favicon->update();
    update();
    fit_to_page();
}

void SiteCustomizationsPopover::select_section(bool)
{
    // Combined list only; the toolbar still distinguishes the click for tooltips.
}

}
