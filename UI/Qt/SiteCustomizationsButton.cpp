/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <UI/Qt/SiteCustomizationsButton.h>
#include <UI/Qt/Theme.h>

#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QStyle>
#include <QStyleOptionToolButton>

namespace Ladybird {

SiteCustomizationsButton::SiteCustomizationsButton(QWidget* parent)
    : QToolButton(parent)
{
    setObjectName("LadybirdSiteCustomizationsButton");
    setAutoRaise(true);
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::StrongFocus);
    // About as wide as the glyph's interior square (18px ink) plus breathing room.
    setFixedSize(20, 30);
    setAccessibleName("Scripts and user CSS for this site");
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
        setToolTip(QStringLiteral("Scripts and user CSS are available on HTTP and HTTPS pages."));
        setAccessibleDescription(toolTip());
        return;
    }
    auto description = count_description(m_executed_scripts, QStringLiteral("script ran"), QStringLiteral("scripts ran"));
    description += QStringLiteral(" · ") + count_description(m_active_styles, QStringLiteral("style applied"), QStringLiteral("styles applied"));
    if (!m_activity_complete)
        description = QStringLiteral("At least ") + description + QStringLiteral(" · Some activity is unavailable");
    setToolTip(description);
    setAccessibleDescription(description);
}

static QString badge_text(u32 count)
{
    return count > 9 ? QStringLiteral("9+") : QString::number(count);
}

void SiteCustomizationsButton::paintEvent(QPaintEvent*)
{
    QStyleOptionToolButton option;
    initStyleOption(&option);
    auto chrome_palette = Theme::chrome_palette(*this);
    auto const& colors = Theme::chrome(chrome_palette);
    option.palette = chrome_palette;
    QPainter painter(this);
    style()->drawPrimitive(QStyle::PE_PanelButtonTool, &option, &painter, this);
    painter.setRenderHint(QPainter::Antialiasing, true);

    // The glyph is painted in its historical 38-wide coordinate space and
    // centered in the compact button here, so the paint geometry below is
    // unchanged. Badges use real button coordinates and stay at the corners.
    painter.save();
    painter.translate((width() - glyph_paint_width) / 2.0, 0);

    auto script_active = m_site_supported && m_executed_scripts > 0;
    auto style_active = m_site_supported && m_active_styles > 0;
    auto script_ink = script_active ? colors.icon : colors.disabled;
    auto style_ink = style_active ? colors.icon : colors.disabled;

    // A small split document: code brackets occupy the upper-left side, while the CSS hash sits
    // on the lower-right side. The diagonal keeps the two activity states visually independent.
    QPainterPath left_clip;
    left_clip.moveTo(7, 5);
    left_clip.lineTo(30, 5);
    left_clip.lineTo(7, 28);
    left_clip.closeSubpath();
    QPainterPath right_clip;
    right_clip.moveTo(30, 5);
    right_clip.lineTo(30, 28);
    right_clip.lineTo(7, 28);
    right_clip.closeSubpath();

    auto draw_document = [&](QColor ink, QPainterPath const& clip) {
        painter.save();
        painter.setClipPath(clip);
        painter.setPen(QPen(ink, 1.35, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.setBrush(Qt::NoBrush);
        painter.drawRoundedRect(QRectF(9, 6, 18, 19), 2, 2);
        painter.drawLine(QPointF(21, 6), QPointF(27, 12));
        painter.drawLine(QPointF(21, 6), QPointF(21, 12));
        painter.drawLine(QPointF(21, 12), QPointF(27, 12));
        painter.restore();
    };
    draw_document(script_ink, left_clip);
    draw_document(style_ink, right_clip);

    painter.save();
    painter.setClipPath(left_clip);
    painter.setPen(QPen(script_ink, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.drawLine(QPointF(15, 13), QPointF(12, 16));
    painter.drawLine(QPointF(12, 16), QPointF(15, 19));
    painter.drawLine(QPointF(18, 13), QPointF(21, 16));
    painter.drawLine(QPointF(21, 16), QPointF(18, 19));
    painter.restore();

    painter.save();
    painter.setClipPath(right_clip);
    painter.setPen(QPen(style_ink, 1.25, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.drawLine(QPointF(23, 15), QPointF(20, 22));
    painter.drawLine(QPointF(27, 15), QPointF(24, 22));
    painter.drawLine(QPointF(20, 18), QPointF(27, 18));
    painter.drawLine(QPointF(19, 21), QPointF(26, 21));
    painter.restore();
    painter.restore();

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
    // Compact corner badges overlapping the glyph corners (like notification
    // dots); sized to the compact button rather than the old 38px one.
    auto badge_width = [](QString const& text) { return text.size() > 1 ? 13.0 : 10.0; };
    if (m_site_supported && !script_text.isEmpty())
        draw_badge(QRectF(1, 2, badge_width(script_text), 9), script_text, script_badge, script_active ? QColor(Qt::white) : colors.icon);
    if (m_site_supported && !style_text.isEmpty())
        draw_badge(QRectF(width() - badge_width(style_text) - 1, height() - 11, badge_width(style_text), 9), style_text, style_badge, style_active ? QColor(Qt::white) : colors.icon);

    if (hasFocus()) {
        QStyleOptionFocusRect focus;
        focus.initFrom(this);
        focus.rect = rect().adjusted(2, 2, -2, -2);
        focus.backgroundColor = colors.field;
        style()->drawPrimitive(QStyle::PE_FrameFocusRect, &focus, &painter, this);
    }
}

void SiteCustomizationsButton::mouseReleaseEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton && rect().contains(event->pos()) && on_section_clicked) {
        // The glyph is split along x + y = 35 in its paint coordinate space:
        // the upper-left triangle is the Scripts half, the lower-right the
        // Styles half.
        auto glyph_x = event->position().x() - (width() - glyph_paint_width) / 2.0;
        on_section_clicked(glyph_x + event->position().y() < 35.0 ? Section::Scripts : Section::Styles);
        return;
    }
    QToolButton::mouseReleaseEvent(event);
}

}
