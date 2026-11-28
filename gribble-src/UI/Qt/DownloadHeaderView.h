/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <UI/Qt/Theme.h>

#include <QFontMetrics>
#include <QHeaderView>
#include <QPainter>
#include <QPainterPath>
#include <QStyle>
#include <QStyleOptionHeader>

namespace Ladybird {

// Keep Qt's native section geometry and interaction state, but paint the label
// ourselves so application panel text colors win over platform header palettes.
class DownloadHeaderView final : public QHeaderView {
public:
    explicit DownloadHeaderView(QWidget* parent)
        : QHeaderView(Qt::Horizontal, parent)
    {
        setObjectName(QStringLiteral("DownloadTableHeader"));
    }

protected:
    void paintSection(QPainter* painter, QRect const& rect, int logical_index) const override
    {
        QStyleOptionHeader option;
        initStyleOption(&option);
        initStyleOptionForIndex(&option, logical_index);
        option.rect = rect;
        auto text = option.text;
        auto is_sorted = isSortIndicatorShown() && sortIndicatorSection() == logical_index;

        painter->save();
        painter->setClipRect(rect);
        style()->drawControl(QStyle::CE_HeaderSection, &option, painter, this);

        auto label_rect = style()->subElementRect(QStyle::SE_HeaderLabel, &option, this);
        auto arrow_rect = is_sorted ? style()->subElementRect(QStyle::SE_HeaderArrow, &option, this) : QRect {};
        if (is_sorted && arrow_rect.isEmpty()) {
            constexpr int arrow_size = 12;
            auto left_to_right = layoutDirection() == Qt::LeftToRight;
            auto arrow_x = left_to_right ? rect.right() - 8 - arrow_size : rect.left() + 8;
            arrow_rect = QRect(arrow_x, rect.center().y() - arrow_size / 2, arrow_size, arrow_size);
        }
        if (is_sorted) {
            if (layoutDirection() == Qt::LeftToRight)
                label_rect.setRight(qMin(label_rect.right(), arrow_rect.left() - 4));
            else
                label_rect.setLeft(qMax(label_rect.left(), arrow_rect.right() + 4));
        }

        auto font = this->font();
        if (is_sorted)
            font.setWeight(QFont::DemiBold);
        painter->setFont(font);
        auto ink = (option.state & QStyle::State_Enabled) ? Theme::panel().text : Theme::panel().muted;
        painter->setPen(ink);
        auto alignment = option.textAlignment | Qt::AlignVCenter;
        painter->drawText(label_rect, alignment, QFontMetrics(font).elidedText(text, Qt::ElideRight, label_rect.width()));

        if (is_sorted) {
            auto center = arrow_rect.center();
            QPainterPath arrow;
            auto down = sortIndicatorOrder() == Qt::DescendingOrder;
            auto direction = down ? 1.0 : -1.0;
            arrow.moveTo(center.x() - 3.5, center.y() - direction * 1.5);
            arrow.lineTo(center.x(), center.y() + direction * 2.0);
            arrow.lineTo(center.x() + 3.5, center.y() - direction * 1.5);
            painter->setRenderHint(QPainter::Antialiasing);
            painter->setBrush(Qt::NoBrush);
            painter->setPen(QPen(Theme::panel().text, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            painter->drawPath(arrow);
        }
        painter->restore();
    }
};

}
