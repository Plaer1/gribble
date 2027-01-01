/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Function.h>
#include <LibWebView/SessionIds.h>

#include <QIcon>
#include <QPixmap>
#include <QPolygonF>
#include <QVariantAnimation>
#include <QWidget>

namespace Ladybird {

class WebContentView;

// The cycler owns the snapshot and activation. Only visible covers hold pixmaps.
class AlbumCoverSwitcher final : public QWidget {
public:
    explicit AlbumCoverSwitcher(QWidget*);

    struct Cover {
        WebView::SessionTabId id;
        int offset;
        QIcon icon;
        QString title;
        QString detail;
        QPixmap preview {};
        QPolygonF hit_area {};
    };

    void set_covers(QList<Cover>, int position, int count);
    void clear();

    Function<void(int)> on_step;
    Function<void(WebView::SessionTabId)> on_choose;
    Function<WebContentView*(WebView::SessionTabId)> loaded_view;

private:
    void paintEvent(QPaintEvent*) override;
    void wheelEvent(QWheelEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseReleaseEvent(QMouseEvent*) override;

    void disconnect_previews();

    QList<Cover> m_covers;
    QList<QMetaObject::Connection> m_preview_connections;
    QVariantAnimation m_slide;
    QPoint m_press;
    qreal m_scroll { 0 };
    qreal m_shift { 0 };
    QString m_counter;
};

}
