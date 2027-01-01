/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <UI/Qt/AlbumCoverSwitcher.h>
#include <UI/Qt/Motion.h>
#include <UI/Qt/SystemAppearance.h>
#include <UI/Qt/WebContentView.h>

#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QWheelEvent>

#include <algorithm>

namespace Ladybird {

AlbumCoverSwitcher::AlbumCoverSwitcher(QWidget* parent)
    : QWidget(parent)
{
    setObjectName("TabCyclerAlbumCover");
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setCursor(Qt::PointingHandCursor);
    m_slide.setDuration(Motion::BASE);
    m_slide.setEasingCurve(Motion::move_easing());
    connect(&m_slide, &QVariantAnimation::valueChanged, this, [this](QVariant const& value) {
        m_shift = value.toReal();
        update();
    });
    connect(&SystemAppearance::the(), &SystemAppearance::reduced_motion_changed, this, [this] {
        m_slide.stop();
        m_shift = 0;
        update();
    });
}

void AlbumCoverSwitcher::disconnect_previews()
{
    for (auto const& connection : m_preview_connections)
        disconnect(connection);
    m_preview_connections.clear();
}

void AlbumCoverSwitcher::clear()
{
    disconnect_previews();
    m_slide.stop();
    m_shift = 0;
    m_scroll = 0;
    m_covers.clear();
    setAccessibleName({});
    update();
}

void AlbumCoverSwitcher::set_covers(QList<Cover> covers, int position, int count)
{
    if (covers.isEmpty()) {
        clear();
        return;
    }

    disconnect_previews();
    int shift = 0;
    auto preview_size = QSize(420, 260) * qMin(devicePixelRatioF(), 2.0);
    for (auto& cover : covers) {
        auto previous = std::find_if(m_covers.cbegin(), m_covers.cend(), [&](auto const& old) { return old.id == cover.id; });
        if (previous != m_covers.cend()) {
            cover.preview = previous->preview;
            if (cover.offset == 0)
                shift = previous->offset;
        }
        // The compositor may answer after the next selection. Look up the ID
        // again on delivery, never keep a tab or an iterator alive for it.
        if (auto* view = loaded_view(cover.id)) {
            if (cover.preview.isNull())
                cover.preview = view->tab_preview_pixmap(preview_size).value_or(QPixmap {});
            auto update_preview = [this, id = cover.id, preview_size, view] {
                auto* current = loaded_view(id);
                if (!current || current != view)
                    return;
                for (auto& item : m_covers) {
                    if (item.id != id)
                        continue;
                    item.preview = current->tab_preview_pixmap(preview_size).value_or(QPixmap {});
                    update();
                    break;
                }
            };
            m_preview_connections.append(connect(view, &WebContentView::tab_preview_changed, this, update_preview, Qt::SingleShotConnection));
        } else {
            cover.preview = {};
        }
        if (cover.offset == 0)
            setAccessibleName(QStringLiteral("%1 — %2").arg(cover.title, cover.detail));
    }

    m_counter = tr("%1 / %2").arg(position).arg(count);
    m_covers.swap(covers);
    m_slide.stop();
    if (shift && isVisible() && !SystemAppearance::prefers_reduced_motion()) {
        auto start = qBound(-1.0, m_shift + shift, 1.0);
        m_slide.setStartValue(start);
        m_slide.setEndValue(0.0);
        m_slide.start();
    } else {
        m_shift = 0;
    }
    update();
}

void AlbumCoverSwitcher::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    painter.setRenderHints(QPainter::Antialiasing | QPainter::SmoothPixmapTransform);
    auto line = fontMetrics().height() + 4;
    auto stage_height = qMax(1, height() - 3 * line - 12);
    auto card_width = qMin(width() * 0.53, stage_height * 1.5);
    QRectF card(-card_width / 2, -card_width / 3, card_width, card_width * 2 / 3);
    // Paint far covers first. Hit testing traverses this order in reverse.
    std::stable_sort(m_covers.begin(), m_covers.end(), [this](Cover const& a, Cover const& b) {
        return qAbs(a.offset + m_shift) > qAbs(b.offset + m_shift);
    });
    for (auto& cover : m_covers) {
        auto x = cover.offset + m_shift;
        auto distance = qAbs(x);
        auto tilt = qBound(-1.0, x, 1.0);
        auto scale = 1 - 0.19 * qMin(distance, 2.0);
        QTransform pose;
        pose.translate(width() / 2.0 + card_width * (0.46 * tilt + 0.18 * x), stage_height / 2.0);
        pose.scale(scale, scale);
        pose.rotate(tilt * 43, Qt::YAxis);
        cover.hit_area = pose.map(QPolygonF(card));

        painter.save();
        painter.setTransform(pose);
        QPainterPath shape;
        shape.addRoundedRect(card, 12, 12);
        painter.fillPath(shape, palette().base());
        painter.setClipPath(shape);
        if (!cover.preview.isNull()) {
            auto source = QSizeF(cover.preview.size());
            auto fit = card.size().scaled(source, Qt::KeepAspectRatio);
            QRectF crop(QPointF((source.width() - fit.width()) / 2, 0), fit);
            painter.drawPixmap(card, cover.preview, crop);
        } else {
            auto size = qMin(64, qRound(card.height() * 0.4));
            cover.icon.paint(&painter, QRect(-size / 2, -size / 2, size, size));
        }
        QColor shade = palette().window().color();
        shade.setAlphaF(qMin(0.65, distance * 0.34));
        painter.fillPath(shape, shade);
        painter.setClipping(false);
        painter.setPen(QPen(cover.offset ? palette().mid() : palette().highlight(), cover.offset ? 1 : 3));
        painter.drawPath(shape);
        painter.restore();

        if (cover.offset)
            continue;
        auto title_font = font();
        title_font.setBold(true);
        painter.setFont(title_font);
        painter.setPen(palette().windowText().color());
        auto title = painter.fontMetrics().elidedText(cover.title, Qt::ElideRight, width() - 36);
        auto title_width = painter.fontMetrics().horizontalAdvance(title);
        auto left = (width() - title_width - 24) / 2;
        cover.icon.paint(&painter, QRect(left, stage_height + (line - 18) / 2, 18, 18));
        painter.drawText(QRect(left + 24, stage_height, title_width + 2, line), Qt::AlignCenter, title);
        painter.setFont(font());
        painter.drawText(QRect(0, stage_height + line, width(), line), Qt::AlignCenter, fontMetrics().elidedText(cover.detail, Qt::ElideMiddle, width() - 8));
        painter.setOpacity(0.75);
        painter.drawText(QRect(0, stage_height + line * 2 + 6, width(), line), Qt::AlignCenter, m_counter);
        painter.setOpacity(1);
    }
}

void AlbumCoverSwitcher::wheelEvent(QWheelEvent* event)
{
    if (event->phase() == Qt::ScrollBegin)
        m_scroll = 0;
    auto delta = event->pixelDelta().isNull() ? event->angleDelta() : event->pixelDelta();
    m_scroll += qAbs(delta.x()) > qAbs(delta.y()) ? delta.x() : delta.y();
    if (qAbs(m_scroll) >= (event->pixelDelta().isNull() ? 120 : 48)) {
        auto direction = m_scroll < 0 ? 1 : -1;
        m_scroll = 0;
        if (on_step)
            on_step(direction);
    }
    event->accept();
}

void AlbumCoverSwitcher::mousePressEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton)
        m_press = event->pos();
}

void AlbumCoverSwitcher::mouseReleaseEvent(QMouseEvent* event)
{
    if (event->button() != Qt::LeftButton)
        return;
    auto delta = event->pos() - m_press;
    if (qAbs(delta.x()) >= 32 && qAbs(delta.x()) > qAbs(delta.y())) {
        if (on_step)
            on_step(delta.x() < 0 ? 1 : -1);
        return;
    }
    if (delta.manhattanLength() > 12)
        return;
    for (auto it = m_covers.crbegin(); it != m_covers.crend(); ++it) {
        if (!it->hit_area.containsPoint(event->position(), Qt::OddEvenFill))
            continue;
        if (on_choose)
            on_choose(it->id);
        return;
    }
}

}
