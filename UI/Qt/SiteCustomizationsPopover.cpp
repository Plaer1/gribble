/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/StringView.h>
#include <UI/Qt/ChromeStyle.h>
#include <UI/Qt/Icon.h>
#include <UI/Qt/SiteCustomizationsPopover.h>
#include <UI/Qt/StringUtils.h>
#include <UI/Qt/Theme.h>

#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QScrollArea>
#include <QScreen>
#include <QSignalBlocker>
#include <QToolButton>
#include <QTimer>
#include <QVBoxLayout>

namespace Ladybird {

static constexpr int CUSTOMIZATIONS_POPOVER_WIDTH = 368;
static constexpr int CUSTOMIZATIONS_POPOVER_MAX_HEIGHT = 520;

static QString qstring_from_ak_string(String const& value)
{
    auto bytes = value.bytes_as_string_view();
    return QString::fromUtf8(bytes.characters_without_null_termination(), static_cast<qsizetype>(bytes.length()));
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

SiteCustomizationsPopover::SiteCustomizationsPopover(QWidget* parent)
    : Popover(parent)
{
    setAccessibleName("Site scripts and user CSS");
    card().setObjectName("LadybirdSiteSettingsPopover");
    card().setFixedWidth(CUSTOMIZATIONS_POPOVER_WIDTH);

    auto* outer = new QVBoxLayout(&card());
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);

    auto* header = new QWidget(&card());
    auto* header_layout = new QHBoxLayout(header);
    header_layout->setContentsMargins(16, 14, 16, 10);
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
    title_stack->addWidget(title);
    m_host_label = new QLabel(header);
    m_host_label->setObjectName("LadybirdSiteSettingsHost");
    m_host_label->setTextFormat(Qt::PlainText);
    title_stack->addWidget(m_host_label);
    header_layout->addLayout(title_stack, 1);
    outer->addWidget(header);

    auto* summary_container = new QWidget(&card());
    auto* summary_layout = new QHBoxLayout(summary_container);
    summary_layout->setContentsMargins(16, 0, 16, 10);
    summary_layout->setSpacing(0);
    m_activity_summary = new QLabel(summary_container);
    m_activity_summary->setObjectName("LadybirdSiteSettingsDetail");
    m_activity_summary->setWordWrap(true);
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

    m_scroll_area = new QScrollArea(&card());
    m_scroll_area->setWidgetResizable(true);
    m_scroll_area->setFrameShape(QFrame::NoFrame);
    m_scroll_area->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto* body = new QWidget;
    auto* body_layout = new QVBoxLayout(body);
    body_layout->setContentsMargins(12, 0, 12, 8);
    body_layout->setSpacing(8);
    m_scroll_area->setWidget(body);

    m_scripts_section = new QWidget(body);
    m_styles_section = new QWidget(body);
    auto make_section = [&](QWidget& section, QString const& heading, bool is_style, QVBoxLayout*& rows) {
        auto* layout = new QVBoxLayout(&section);
        layout->setContentsMargins(10, 8, 10, 8);
        layout->setSpacing(4);
        auto* header_row = new QHBoxLayout;
        header_row->setContentsMargins(0, 0, 0, 0);
        auto* section_title = new QLabel(heading, &section);
        section_title->setObjectName("LadybirdSiteSettingsHost");
        header_row->addWidget(section_title, 1);
        auto* new_button = make_link(section, QStringLiteral("New"));
        new_button->setAccessibleName(QStringLiteral("Create a new %1").arg(is_style ? QStringLiteral("user style") : QStringLiteral("user script")));
        QObject::connect(new_button, &QPushButton::clicked, this, [this, is_style] {
            close();
            if (on_open_manager)
                on_open_manager(is_style, {}, true);
        });
        header_row->addWidget(new_button);
        auto* manage_button = make_link(section, QStringLiteral("Manage"));
        manage_button->setAccessibleName(QStringLiteral("Manage %1").arg(is_style ? QStringLiteral("user styles") : QStringLiteral("userscripts")));
        QObject::connect(manage_button, &QPushButton::clicked, this, [this, is_style] {
            close();
            if (on_open_manager)
                on_open_manager(is_style, {}, false);
        });
        header_row->addWidget(manage_button);
        layout->addLayout(header_row);

        auto* gate_row = new QHBoxLayout;
        auto* gate_label = new QLabel(is_style ? QStringLiteral("Allow user CSS on this site") : QStringLiteral("Allow scripts on this site"), &section);
        gate_label->setObjectName("LadybirdPopoverDetail");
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
    body_layout->addWidget(m_scripts_section);
    body_layout->addWidget(m_styles_section);
    m_status = new QLabel(body);
    m_status->setObjectName("LadybirdSiteSettingsDetail");
    m_status->setWordWrap(true);
    m_status->setContentsMargins(2, 4, 2, 4);
    body_layout->addWidget(m_status);
    m_more_button = make_link(*body, QStringLiteral("Show more matching items"));
    m_more_button->setVisible(false);
    QObject::connect(m_more_button, &QPushButton::clicked, this, [this] {
        if (!on_request_page)
            return;
        if (m_retry_page_request) {
            m_expected_page_offset = 0;
            on_request_page(0);
            return;
        }
        if (!m_page.has_more)
            return;
        m_expected_page_offset = m_page.next_offset;
        on_request_page(m_page.next_offset);
    });
    body_layout->addWidget(m_more_button);
    body_layout->addStretch(1);
    m_scroll_area->setWidget(body);
    outer->addWidget(m_scroll_area, 1);

    set_site({}, {}, false, false);
}

void SiteCustomizationsPopover::set_site(String host, String url, bool is_private, bool site_supported, QIcon favicon)
{
    m_host = AK::move(host);
    m_url = AK::move(url);
    m_is_private = is_private;
    m_site_supported = site_supported;
    m_favicon->setPixmap(favicon.isNull() ? create_chrome_icon(ChromeIcon::Globe, Theme::panel().muted).pixmap(QSize(16, 16), devicePixelRatioF()) : favicon.pixmap(QSize(16, 16), devicePixelRatioF()));
    m_host_label->setText(m_host.is_empty() ? QStringLiteral("This page") : qstring_from_ak_string(m_host));
    m_executed_scripts = 0;
    m_active_styles = 0;
    m_activity_complete = false;
    m_activity_revision = 0;
    m_page = {};
    m_expected_page_offset = 0;
    m_has_received_page = false;
    m_retry_page_request = false;
    m_more_button->setText(QStringLiteral("Show more matching items"));
    m_reload_row->hide();
    update_summary();
    rebuild_sections();
    fit_to_page();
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
        rebuild_sections();
        m_status->setText(qstring_from_ak_string(page.error));
        m_more_button->setText(QStringLiteral("Retry"));
        m_more_button->setVisible(m_site_supported);
        fit_to_page();
        return;
    }
    if (page.activity_revision < m_activity_revision)
        return;
    m_retry_page_request = false;
    if (page.offset > 0 && page.activity_revision != m_page.activity_revision) {
        // Activity changed while the user paged through a bounded candidate scan. Restart the
        // cursor so rows from different active-document snapshots are never mixed.
        m_status->setText(QStringLiteral("Refreshing current-page matches…"));
        m_expected_page_offset = 0;
        if (on_request_page)
            on_request_page(0);
        return;
    }
    m_has_received_page = true;
    m_more_button->setText(QStringLiteral("Show more matching items"));
    if (page.offset == 0)
        m_page = page;
    else {
        // The backend cursor spans prioritized active rows and generic candidates; consumed
        // candidates can outnumber returned rows. Append only the requested cursor page.
        for (auto const& row : page.rows)
            m_page.rows.append(row);
        m_page.offset = page.offset;
        m_page.next_offset = page.next_offset;
        m_page.has_more = page.has_more;
        m_page.error = page.error;
        m_page.scripts_globally_enabled = page.scripts_globally_enabled;
        m_page.styles_globally_enabled = page.styles_globally_enabled;
        m_page.activity_revision = page.activity_revision;
        m_page.activity_complete = page.activity_complete;
        m_page.executed_script_count = page.executed_script_count;
        m_page.active_style_count = page.active_style_count;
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

    rebuild_sections();
    update_summary();
    fit_to_page();
}

void SiteCustomizationsPopover::set_reload_required(bool required, QString message)
{
    m_reload_row->setVisible(required);
    m_reload_message->setText(message.isEmpty() ? QStringLiteral("Changes to active items take effect after a reload.") : message);
    fit_to_page();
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

    u32 visible_scripts = 0;
    u32 visible_styles = 0;
    for (auto const& item : m_page.rows) {
        bool is_script = !item.is_style;
        bool is_relevant = is_script
            ? (item.metadata_matches || item.metadata_preview_unavailable || item.site_disabled || item.script_activity != "not-matched"sv)
            : (item.metadata_matches || item.metadata_preview_unavailable || item.site_disabled || item.style_active_here);
        if (!is_relevant)
            continue;
        auto* section = is_script ? m_scripts_section : m_styles_section;
        auto* rows = is_script ? m_scripts_rows : m_styles_rows;
        auto* row = new QWidget(section);
        auto* row_layout = new QHBoxLayout(row);
        row_layout->setContentsMargins(0, 2, 0, 2);
        row_layout->setSpacing(6);
        auto* detail = new QLabel(row);
        detail->setObjectName("LadybirdSiteSettingsDetail");
        detail->setTextFormat(Qt::PlainText);
        detail->setWordWrap(false);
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
        detail->setText(name + QStringLiteral("\n") + status);
        detail->setToolTip(name + QStringLiteral(" — ") + status);
        row_layout->addWidget(detail, 1);

        auto* enabled = new PopoverSwitch(row);
        enabled->setAccessibleName(QStringLiteral("Enable %1 for this site").arg(name));
        bool global_enabled = is_script ? m_page.scripts_globally_enabled : m_page.styles_globally_enabled;
        enabled->setChecked(item.enabled && global_enabled && !item.site_disabled);
        enabled->setEnabled(m_site_supported && item.enabled && global_enabled && m_page.error.is_empty());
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
                on_open_manager(!is_script, item.installation_id, false);
        });
        row_layout->addWidget(edit);
        rows->addWidget(row);
        is_script ? ++visible_scripts : ++visible_styles;
    }

    if (m_page.error.is_empty()) {
        if (!m_site_supported) {
            m_status->setText(QStringLiteral("Scripts and user CSS are available on HTTP and HTTPS pages."));
        } else if (!m_has_received_page) {
            m_status->setText(QStringLiteral("Loading matching items…"));
        } else if (visible_scripts == 0 && visible_styles == 0 && !m_page.has_more) {
            m_status->setText(QStringLiteral("No matching scripts or user CSS are installed for this page."));
        } else if (visible_scripts || visible_styles) {
            m_status->setText(m_page.has_more
                    ? QStringLiteral("Showing matching items first. More installed items are available below.")
                    : QStringLiteral("Only items that match or have activity on this page are shown."));
        } else {
            m_status->setText(m_page.has_more ? QStringLiteral("More installed items are available below.") : QStringLiteral("No matching scripts or user CSS are installed for this page."));
        }
    }
    m_more_button->setVisible(m_site_supported && m_page.has_more && m_page.error.is_empty());
}

void SiteCustomizationsPopover::update_summary()
{
    auto script_summary = QStringLiteral("%1 %2 ran").arg(m_executed_scripts).arg(m_executed_scripts == 1 ? QStringLiteral("script") : QStringLiteral("scripts"));
    auto style_summary = QStringLiteral("%1 %2 applied").arg(m_active_styles).arg(m_active_styles == 1 ? QStringLiteral("style") : QStringLiteral("styles"));
    m_activity_summary->setText(m_activity_complete
            ? script_summary + QStringLiteral(" · ") + style_summary
            : QStringLiteral("At least ") + script_summary + QStringLiteral(" · ") + style_summary + QStringLiteral(" · Some activity is unavailable"));
}

void SiteCustomizationsPopover::fit_to_page()
{
    // Rows are rebuilt dynamically while this popover can already be visible. Let Qt
    // process their show/layout events first so hidden-until-shown children are reflected
    // in the content hint instead of sizing the card from just the section headings.
    QTimer::singleShot(0, this, [this] {
        auto* outer_layout = card().layout();
        auto* body = m_scroll_area->widget();
        if (body->layout())
            body->layout()->activate();
        if (outer_layout)
            outer_layout->activate();

        // QScrollArea's own sizeHint is intentionally small; replace that placeholder in the
        // card's natural height with the actual content height before applying the popup cap.
        auto natural_card_height = outer_layout ? outer_layout->sizeHint().height() : card().sizeHint().height();
        auto scroll_area_hint = m_scroll_area->sizeHint().height();
        auto body_content_height = body->sizeHint().height() + 2 * m_scroll_area->frameWidth();
        auto desired_height = natural_card_height - scroll_area_hint + body_content_height;
        desired_height = min(CUSTOMIZATIONS_POPOVER_MAX_HEIGHT, max(260, desired_height));
        if (auto* screen = QGuiApplication::screenAt(mapToGlobal(rect().center())))
            desired_height = min(desired_height, max(260, screen->availableGeometry().height() - 100));
        card().setFixedHeight(desired_height);
        adjustSize();
    });
}

void SiteCustomizationsPopover::update_chrome_style(QPalette const& palette)
{
    setPalette(palette);
    setStyleSheet(ChromeStyle::site_settings_popover_style_sheet(palette));
    m_favicon->update();
    update();
}

}
