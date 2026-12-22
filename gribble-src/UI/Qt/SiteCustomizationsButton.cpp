/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <UI/Qt/ChromeStyle.h>
#include <UI/Qt/SiteCustomizationsButton.h>
#include <UI/Qt/Theme.h>

#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>

namespace Ladybird {

static constexpr int ICON_COORDINATE_SIZE = 24;

SiteCustomizationsButton::SiteCustomizationsButton(QWidget* parent)
    : QToolButton(parent)
{
    setObjectName("LadybirdSiteCustomizationsButton");
    setAutoRaise(true);
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::StrongFocus);
    setFixedSize(31, ICON_COORDINATE_SIZE);
    setAccessibleName(QObject::tr("Scripts and user CSS for this site"));
    connect(this, &QToolButton::clicked, this, [this] {
        auto section = m_clicked_section;
        m_clicked_section = Section::Scripts;
        if (on_section_clicked)
            on_section_clicked(section);
    });
    update_accessible_description();
}

void SiteCustomizationsButton::set_activity(u32 executed_scripts, u32 active_styles, bool site_supported, bool activity_complete)
{
    if (m_executed_scripts == executed_scripts && m_active_styles == active_styles && m_site_supported == site_supported && m_activity_complete == activity_complete)
        return;
    m_executed_scripts = executed_scripts;
    m_active_styles = active_styles;
    m_site_supported = site_supported;
    m_activity_complete = activity_complete;
    update_accessible_description();
    update();
}

static QString count_description(u32 count, QString const& singular, QString const& plural)
{
    return QStringLiteral("%1 %2").arg(count).arg(count == 1 ? singular : plural);
}

void SiteCustomizationsButton::update_accessible_description()
{
    if (!m_site_supported) {
        setToolTip(QObject::tr("Scripts and user CSS are available on HTTP and HTTPS pages."));
        setAccessibleDescription(toolTip());
        return;
    }
    auto description = count_description(m_executed_scripts, QObject::tr("script ran"), QObject::tr("scripts ran"));
    description += QStringLiteral(" · ") + count_description(m_active_styles, QObject::tr("style applied"), QObject::tr("styles applied"));
    if (!m_activity_complete)
        description = QObject::tr("At least ") + description + QObject::tr(" · Some activity is unavailable");
    setToolTip(description);
    setAccessibleDescription(description);
}

static QString badge_text(u32 count)
{
    return count > 9 ? QStringLiteral("9+") : QString::number(count);
}

void SiteCustomizationsButton::paintEvent(QPaintEvent*)
{
    auto const& colors = Theme::chrome(*this);
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);

    auto tile = QRectF(rect()).adjusted(1, 1, -1, -1);
    auto corner_radius = Theme::chrome_corner_radius(ChromeStyle::CONTROL_FRAME_RADIUS);
    if (underMouse() || isDown() || (hasFocus() && testAttribute(Qt::WA_KeyboardFocusChange))) {
        painter.setPen(hasFocus() && testAttribute(Qt::WA_KeyboardFocusChange) ? QPen(Theme::focus_edge()) : QPen(Qt::NoPen));
        painter.setBrush(underMouse() || isDown() ? QBrush(colors.hover) : QBrush(Qt::NoBrush));
        painter.drawRoundedRect(tile, corner_radius, corner_radius);
    }

    auto script_active = m_site_supported && m_executed_scripts > 0;
    auto style_active = m_site_supported && m_active_styles > 0;
    auto script_ink = script_active ? colors.icon : colors.disabled;
    auto style_ink = style_active ? colors.icon : colors.disabled;

    // Draw the two symbols separately so the dividing line never clips either one.
    painter.translate((width() - ICON_COORDINATE_SIZE) / 2.0, 0);
    auto icon_frame = QRectF(3.5, 3.5, 17, 17);
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(m_site_supported ? colors.muted : colors.disabled, 1.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.drawRoundedRect(icon_frame, 2.5, 2.5);
    painter.drawLine(QPointF(4.5, 19.5), QPointF(19.5, 4.5));

    painter.setPen(QPen(script_ink, 1.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    QPainterPath code;
    code.moveTo(10, 7);
    code.lineTo(7.5, 9.5);
    code.lineTo(10, 12);
    painter.drawPath(code);

    painter.setPen(QPen(style_ink, 1.1, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.drawLine(QPointF(14.5, 13), QPointF(13, 18));
    painter.drawLine(QPointF(17.5, 13), QPointF(16, 18));
    painter.drawLine(QPointF(12.5, 14.5), QPointF(18, 14.5));
    painter.drawLine(QPointF(12, 16.5), QPointF(17.5, 16.5));

    auto script_badge = script_active ? Theme::accent_fill() : colors.toolbar;
    auto style_badge = style_active ? Theme::accent_fill() : colors.toolbar;
    auto draw_badge = [&](QRectF rect, QString const& text, QColor background, QColor ink) {
        painter.setPen(QPen(colors.separator, 0.7));
        painter.setBrush(background);
        painter.drawRoundedRect(rect, rect.height() / 2, rect.height() / 2);
        painter.setPen(ink);
        auto badge_font = painter.font();
        badge_font.setPixelSize(7);
        badge_font.setBold(true);
        painter.setFont(badge_font);
        painter.drawText(rect, Qt::AlignCenter, text);
    };
    auto badge = [&](u32 count) {
        if (m_activity_complete)
            return count ? badge_text(count) : QString {};
        if (!count)
            return QStringLiteral("?");
        return count > 9 ? QStringLiteral("9+") : QStringLiteral("%1+").arg(count);
    };
    auto script_text = badge(m_executed_scripts);
    auto style_text = badge(m_active_styles);
    auto badge_width = [](QString const& text) { return text.size() > 1 ? 13.0 : 10.0; };
    // The script badge hangs off the icon's left wall and the style badge off its right wall,
    // each centred on that wall.
    if (m_site_supported && !script_text.isEmpty()) {
        auto badge_w = badge_width(script_text);
        draw_badge(QRectF(icon_frame.left() - badge_w / 2, 0.5, badge_w, 8), script_text, script_badge, script_active ? QColor(Qt::white) : colors.icon);
    }
    if (m_site_supported && !style_text.isEmpty()) {
        auto badge_w = badge_width(style_text);
        draw_badge(QRectF(icon_frame.right() - badge_w / 2, height() - 8.5, badge_w, 8), style_text, style_badge, style_active ? QColor(Qt::white) : colors.icon);
    }
}

void SiteCustomizationsButton::mouseReleaseEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton && isDown() && hitButton(event->pos()))
        m_clicked_section = event->position().x() + event->position().y() < (width() + ICON_COORDINATE_SIZE) / 2.0 ? Section::Scripts : Section::Styles;
    QToolButton::mouseReleaseEvent(event);
}

}
