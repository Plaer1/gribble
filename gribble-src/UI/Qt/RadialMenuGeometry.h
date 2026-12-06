/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <LibWebCommon/Interaction/MouseConfiguration.h>

#include <QPainterPath>
#include <QPointF>
#include <QRectF>
#include <QVector>

namespace Ladybird {

struct RadialNodeGeometry {
    int item_index { -1 };
    QRectF rect;
    QPointF target_center;
    qreal angle_degrees { 0 };
};

struct RadialLayoutGeometry {
    QPointF center;
    QRectF bounds;
    QVector<RadialNodeGeometry> nodes;
    int first_visible_index { 0 };
    int page_size { 0 };
    qreal wheel_radius { 0 };
};

class RadialMenuGeometry {
public:
    // Local to the layout center, so the widget may move or change device-pixel scale.
    static QVector<QPainterPath> connection_paths(RadialLayoutGeometry const&, Web::Interaction::RadialMenuConfiguration const&);
    static RadialLayoutGeometry calculate(QRectF available_geometry, QPointF anchor, int item_count,
        Web::Interaction::RadialMenuConfiguration const&, int page = 0, bool is_submenu = false,
        QPointF parent_node_center = {}, QPointF parent_origin = {});
};

}
