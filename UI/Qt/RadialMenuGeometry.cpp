/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <UI/Qt/RadialMenuGeometry.h>

#include <algorithm>
#include <cmath>

namespace Ladybird {

static constexpr qreal pi = 3.14159265358979323846;
static constexpr qreal target_gutter = 12.0;

static qreal normalized_angle(qreal angle)
{
    auto result = std::fmod(angle, 360.0);
    if (result < 0)
        result += 360.0;
    return result;
}

static int max_separated_items_on_ring(qreal radius, qreal node_size)
{
    auto minimum_center_spacing = node_size + target_gutter;
    if (radius < minimum_center_spacing / 2.0)
        return 1;
    auto minimum_angle = 2.0 * std::asin(std::min(1.0, minimum_center_spacing / (2.0 * radius)));
    return std::max(1, static_cast<int>(std::floor((2.0 * pi) / minimum_angle)));
}

RadialLayoutGeometry RadialMenuGeometry::calculate(QRectF available_geometry, QPointF anchor, int item_count,
    Web::Interaction::RadialMenuConfiguration const& options, int page, bool is_submenu,
    QPointF parent_node_center, QPointF parent_origin)
{
    RadialLayoutGeometry result;
    if (available_geometry.isEmpty() || item_count <= 0)
        return result;

    auto node_size = std::max(24.0, options.node_size);
    auto maximum_label_width = std::max(node_size, available_geometry.width() - 16.0);
    auto half_label_extent = options.show_labels ? std::min(options.label_width, maximum_label_width) / 2.0 : 0.0;
    auto half_extent = std::max(node_size / 2.0, half_label_extent);
    auto safe_half_extent = options.edge_policy == Web::Interaction::RadialEdgePolicy::Fit ? half_extent : node_size / 2.0;
    auto available_radius = std::max(node_size / 2.0, std::min(available_geometry.width(), available_geometry.height()) / 2.0 - safe_half_extent - 10.0);
    auto base_radius = std::min(options.radius, std::max(node_size * 0.8, available_radius * 0.62));
    auto ring_spacing = std::max(node_size + target_gutter, options.ring_gap);
    auto per_ring = std::min(static_cast<int>(options.items_per_ring), max_separated_items_on_ring(base_radius, node_size));
    auto ring_count = std::clamp(static_cast<int>((available_radius - base_radius) / ring_spacing) + 1, 1, 3);
    auto submenu_distance = std::min(options.submenu_distance, available_radius);

    if (is_submenu) {
        switch (options.submenu_layout) {
        case Web::Interaction::RadialSubmenuLayout::Fan: {
            auto curve_factor = 1.0 + std::abs(options.submenu_curve) * 0.25;
            submenu_distance = std::min(options.submenu_distance, available_radius / curve_factor);
            auto minimum_fan_radius = submenu_distance * (1.0 - std::abs(options.submenu_curve) * 0.25);
            auto minimum_angle = 2.0 * std::asin(std::min(1.0, (node_size + target_gutter) / (2.0 * std::max(node_size / 2.0, minimum_fan_radius)))) * 180.0 / pi;
            per_ring = std::max(1, static_cast<int>(std::floor(options.fan_sweep / std::max(1.0, minimum_angle))) + 1);
            ring_count = 1;
            break;
        }
        case Web::Interaction::RadialSubmenuLayout::Rings: {
            auto ring_clearance = std::max(options.ring_gap, std::max(options.dead_zone, 16.0) + node_size / 2.0 + 4.0);
            per_ring = std::min(per_ring, max_separated_items_on_ring(ring_clearance, node_size));
            ring_count = std::clamp(static_cast<int>((available_radius - ring_clearance) / ring_spacing) + 1, 1, 3);
            break;
        }
        case Web::Interaction::RadialSubmenuLayout::Replace:
            break;
        }
    }

    auto page_capacity = std::max(1, per_ring * ring_count);
    result.page_size = page_capacity;
    auto page_count = std::max(1, (item_count + page_capacity - 1) / page_capacity);
    page = std::clamp(page, 0, page_count - 1);
    result.first_visible_index = page * page_capacity;
    auto visible_count = std::min(page_capacity, item_count - result.first_visible_index);
    auto actual_ring_count = (visible_count + per_ring - 1) / per_ring;

    auto first_ring_radius = is_submenu && options.submenu_layout == Web::Interaction::RadialSubmenuLayout::Rings
        ? std::max(options.ring_gap, std::max(options.dead_zone, 16.0) + node_size / 2.0 + 4.0)
        : base_radius;
    auto furthest_radius = first_ring_radius + std::max(0, actual_ring_count - 1) * ring_spacing;
    if (!is_submenu && options.layout == Web::Interaction::RadialMenuLayout::Curved)
        furthest_radius += std::max(0.0, options.submenu_curve) * std::min(10.0, ring_spacing * 0.12);
    if (!is_submenu && options.layout == Web::Interaction::RadialMenuLayout::Spiral)
        furthest_radius += std::max(0, per_ring - 1) / static_cast<qreal>(std::max(1, per_ring)) * std::min(ring_spacing * 0.18, node_size * 0.18);
    if (is_submenu && options.submenu_layout == Web::Interaction::RadialSubmenuLayout::Fan)
        furthest_radius = submenu_distance * (1.0 + std::max(0.0, options.submenu_curve) * 0.25);
    auto radial_extent = furthest_radius + half_extent + 10.0;

    QPointF center = anchor;
    qreal fan_center_angle = options.start_angle;
    if (is_submenu && options.submenu_layout != Web::Interaction::RadialSubmenuLayout::Replace) {
        if (options.submenu_layout == Web::Interaction::RadialSubmenuLayout::Rings) {
            center = parent_node_center;
        } else {
            auto outward = parent_node_center - parent_origin;
            auto outward_length = std::hypot(outward.x(), outward.y());
            if (outward_length > 0.001) {
                fan_center_angle = std::atan2(outward.y(), outward.x()) * 180.0 / pi;
                center = parent_node_center + outward / outward_length * (submenu_distance * 0.55);
            } else {
                center = parent_node_center;
            }
        }
    }

    if (options.edge_policy == Web::Interaction::RadialEdgePolicy::Fit) {
        auto left = available_geometry.left() + radial_extent;
        auto right = available_geometry.right() - radial_extent;
        auto top = available_geometry.top() + radial_extent;
        auto bottom = available_geometry.bottom() - radial_extent;
        center.setX(left > right ? available_geometry.center().x() : std::clamp(center.x(), left, right));
        center.setY(top > bottom ? available_geometry.center().y() : std::clamp(center.y(), top, bottom));
    } else {
        auto node_extent = furthest_radius + node_size / 2.0 + 4.0;
        auto left = available_geometry.left() + node_extent;
        auto right = available_geometry.right() - node_extent;
        auto top = available_geometry.top() + node_extent;
        auto bottom = available_geometry.bottom() - node_extent;
        center.setX(left > right ? available_geometry.center().x() : std::clamp(center.x(), left, right));
        center.setY(top > bottom ? available_geometry.center().y() : std::clamp(center.y(), top, bottom));
    }

    result.center = center;
    auto extent = std::min(radial_extent, std::min(available_geometry.width(), available_geometry.height()) / 2.0);
    result.bounds = QRectF(center - QPointF(extent, extent), QSizeF(extent * 2.0, extent * 2.0)).intersected(available_geometry);
    auto direction = options.clockwise ? 1.0 : -1.0;

    for (int visible_index = 0; visible_index < visible_count; ++visible_index) {
        auto absolute_index = result.first_visible_index + visible_index;
        auto ring = visible_index / per_ring;
        auto slot = visible_index % per_ring;
        auto items_in_ring = std::min(per_ring, visible_count - ring * per_ring);
        qreal angle = 0;
        qreal radius = first_ring_radius + ring * ring_spacing;

        if (is_submenu && options.submenu_layout == Web::Interaction::RadialSubmenuLayout::Fan) {
            auto denominator = items_in_ring - 1;
            auto normalized = denominator > 0 ? (slot - denominator / 2.0) / (denominator / 2.0) : 0.0;
            angle = fan_center_angle + direction * normalized * options.fan_sweep / 2.0;
            radius = submenu_distance * (1.0 + options.submenu_curve * normalized * normalized * 0.25);
        } else if (options.layout == Web::Interaction::RadialMenuLayout::Spiral && !is_submenu) {
            angle = options.start_angle + direction * (slot * 360.0 / std::max(1, items_in_ring) + ring * 137.507764);
            radius += (slot / std::max(1.0, static_cast<qreal>(per_ring))) * std::min(ring_spacing * 0.18, node_size * 0.18);
        } else {
            angle = options.start_angle + direction * slot * 360.0 / std::max(1, items_in_ring);
            if (!is_submenu && options.layout == Web::Interaction::RadialMenuLayout::Curved) {
                auto normalized = items_in_ring <= 1 ? 0.0 : (2.0 * slot / (items_in_ring - 1.0) - 1.0);
                radius += std::abs(normalized) * std::min(10.0, ring_spacing * 0.12) * options.submenu_curve;
            }
        }

        auto radians = normalized_angle(angle) * pi / 180.0;
        QPointF target { center.x() + std::cos(radians) * radius, center.y() + std::sin(radians) * radius };
        result.nodes.append({ absolute_index, QRectF(target.x() - node_size / 2.0, target.y() - node_size / 2.0, node_size, node_size), target, angle });
    }
    return result;
}

}
