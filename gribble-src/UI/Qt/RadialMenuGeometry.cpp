/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <UI/Qt/RadialMenuGeometry.h>

#include <QLineF>
#include <algorithm>
#include <cmath>

namespace Ladybird {

static constexpr qreal pi = 3.14159265358979323846;
static constexpr qreal target_gutter = 12.0;

static bool is_true_radial_style(Web::Interaction::RadialMenuStyle style)
{
    return style == Web::Interaction::RadialMenuStyle::HexRadial
        || style == Web::Interaction::RadialMenuStyle::TrueRadial
        || style == Web::Interaction::RadialMenuStyle::FullTrueRadial;
}

QVector<QPainterPath> RadialMenuGeometry::connection_paths(RadialLayoutGeometry const& geometry, Web::Interaction::RadialMenuConfiguration const& options)
{
    using Web::Interaction::RadialMenuLayout;
    // True-radial styles place items on real rings and must not draw the curved web spokes.
    if (is_true_radial_style(options.style))
        return {};
    if (options.layout != RadialMenuLayout::Curved && options.layout != RadialMenuLayout::Wheel)
        return {};
    QVector<QPainterPath> paths;
    paths.reserve(geometry.nodes.size());
    for (auto const& node : geometry.nodes) {
        auto target = node.target_center - geometry.center;
        QPainterPath path;
        path.moveTo(0, 0);
        auto radius = std::hypot(target.x(), target.y());
        if (options.layout == RadialMenuLayout::Curved) {
            auto perpendicular = QPointF(-target.y(), target.x());
            auto midpoint = target / 2 + perpendicular / std::max<qreal>(1, radius) * (options.submenu_curve * 14.0);
            path.quadTo(midpoint, target);
        } else {
            auto ring_count = 0;
            for (auto const& candidate : geometry.nodes) {
                if (std::abs(QLineF(geometry.center, candidate.target_center).length() - radius) < 1.0)
                    ++ring_count;
            }
            auto sector = 360.0 / std::max(1, ring_count);
            auto first_angle = (node.angle_degrees - sector * 0.45) * pi / 180.0;
            auto last_angle = (node.angle_degrees + sector * 0.45) * pi / 180.0;
            auto outer_radius = radius + node.rect.width() * 0.72;
            for (int sample = 0; sample <= 10; ++sample) {
                auto angle = first_angle + (last_angle - first_angle) * sample / 10.0;
                path.lineTo(std::cos(angle) * outer_radius, std::sin(angle) * outer_radius);
            }
            path.closeSubpath();
        }
        paths.append(AK::move(path));
    }
    return paths;
}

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


struct FlowCandidate {
    QPointF center;
    QRectF node_rect;
    QRectF caption_rect;
    qreal distance { 0 };
    qreal angle { 0 };
};

static qreal angular_progress(qreal angle, qreal preferred_angle, bool clockwise)
{
    return clockwise ? normalized_angle(angle - preferred_angle) : normalized_angle(preferred_angle - angle);
}

static qreal flow_label_width(QRectF available_geometry, Web::Interaction::RadialMenuConfiguration const& options, qreal node_size)
{
    if (!options.show_labels)
        return 0;
    return std::min(std::max(node_size, options.label_width), std::max(0.0, available_geometry.width() - 8.0));
}

static QRectF center_action_rect(QPointF center, Web::Interaction::RadialMenuConfiguration const& options)
{
    auto radius = std::max(options.dead_zone, 16.0);
    return QRectF(center.x() - radius, center.y() - radius, radius * 2.0, radius * 2.0);
}

static QRectF caption_rect(QRectF node_rect, qreal label_width, Web::Interaction::RadialMenuConfiguration const& options)
{
    if (!options.show_labels || label_width <= 0)
        return {};
    return QRectF(node_rect.center().x() - label_width / 2.0, node_rect.bottom() + 3.0, label_width, 24.0);
}

static bool candidate_footprints_overlap(FlowCandidate const& first, FlowCandidate const& second,
    Web::Interaction::RadialMenuConfiguration const& options, qreal node_size, qreal label_width)
{
    if (QLineF(first.center, second.center).length() + 0.01 < node_size + target_gutter)
        return true;
    if (!options.show_labels || label_width <= 0)
        return false;
    auto first_caption = first.caption_rect.adjusted(-4, -4, 4, 4);
    auto second_caption = second.caption_rect.adjusted(-4, -4, 4, 4);
    return first_caption.intersects(second_caption)
        || first_caption.intersects(second.node_rect)
        || second_caption.intersects(first.node_rect);
}

static bool geometry_footprints_are_separated(RadialLayoutGeometry const& geometry,
    Web::Interaction::RadialMenuConfiguration const& options, qreal node_size, qreal label_width)
{
    for (qsizetype first_index = 0; first_index < geometry.nodes.size(); ++first_index) {
        auto const& first_node = geometry.nodes[first_index];
        FlowCandidate first { first_node.target_center, first_node.rect, caption_rect(first_node.rect, label_width, options), 0, first_node.angle_degrees };
        for (qsizetype second_index = first_index + 1; second_index < geometry.nodes.size(); ++second_index) {
            auto const& second_node = geometry.nodes[second_index];
            FlowCandidate second { second_node.target_center, second_node.rect, caption_rect(second_node.rect, label_width, options), 0, second_node.angle_degrees };
            if (candidate_footprints_overlap(first, second, options, node_size, label_width))
                return false;
        }
    }
    return true;
}

static bool template_content_is_fully_visible(RadialLayoutGeometry const& geometry, QRectF available_geometry,
    Web::Interaction::RadialMenuConfiguration const& options, qreal node_size)
{
    if (!available_geometry.contains(center_action_rect(geometry.center, options)))
        return false;
    auto label_width = flow_label_width(available_geometry, options, node_size);
    for (auto const& node : geometry.nodes) {
        if (!available_geometry.contains(node.rect))
            return false;
        if (options.show_labels) {
            auto caption = caption_rect(node.rect, label_width, options);
            if (!available_geometry.contains(caption) || caption.adjusted(-4, -4, 4, 4).intersects(center_action_rect(geometry.center, options)))
                return false;
        }
    }
    return geometry_footprints_are_separated(geometry, options, node_size, label_width);
}

static QRectF geometry_bounds_including_controls(RadialLayoutGeometry const& geometry, QRectF available_geometry,
    Web::Interaction::RadialMenuConfiguration const& options, qreal node_size)
{
    auto bounds = geometry.bounds.united(center_action_rect(geometry.center, options));
    auto label_width = flow_label_width(available_geometry, options, node_size);
    for (auto const& node : geometry.nodes) {
        bounds = bounds.united(node.rect);
        if (options.show_labels)
            bounds = bounds.united(caption_rect(node.rect, label_width, options));
    }
    return bounds.intersected(available_geometry);
}

static QPointF legacy_template_center(QRectF available_geometry, QPointF anchor,
    Web::Interaction::RadialMenuConfiguration const& options, bool is_submenu,
    QPointF parent_node_center, QPointF parent_origin)
{
    if (!is_submenu || options.submenu_layout == Web::Interaction::RadialSubmenuLayout::Replace)
        return anchor;
    if (options.submenu_layout == Web::Interaction::RadialSubmenuLayout::Rings)
        return parent_node_center;

    auto node_size = std::max(24.0, options.node_size);
    auto available_radius = std::max(node_size / 2.0, std::min(available_geometry.width(), available_geometry.height()) / 2.0 - node_size / 2.0 - 10.0);
    auto curve_factor = 1.0 + std::abs(options.submenu_curve) * 0.25;
    auto submenu_distance = std::min(options.submenu_distance, available_radius / curve_factor);
    auto outward = parent_node_center - parent_origin;
    auto length = std::hypot(outward.x(), outward.y());
    if (length <= 0.001)
        return parent_node_center;
    return parent_node_center + outward / length * (submenu_distance * 0.55);
}

static RadialLayoutGeometry calculate_flow_layout(QRectF available_geometry, QPointF anchor, int item_count,
    Web::Interaction::RadialMenuConfiguration const& options, int page, bool is_submenu,
    QPointF parent_node_center, QPointF parent_origin)
{
    auto node_size = std::max(24.0, options.node_size);
    auto fitted_options = options;
    fitted_options.edge_policy = Web::Interaction::RadialEdgePolicy::Clamp;
    auto fitted_template = RadialMenuGeometry::calculate(available_geometry, anchor, item_count, fitted_options, 0, is_submenu, parent_node_center, parent_origin);
    auto intended_center = legacy_template_center(available_geometry, anchor, fitted_options, is_submenu, parent_node_center, parent_origin);
    auto fitted_template_is_usable = !fitted_template.nodes.isEmpty()
        && QLineF(fitted_template.center, intended_center).length() < 0.01
        && template_content_is_fully_visible(fitted_template, available_geometry, options, node_size);
    if (fitted_template_is_usable) {
        auto fitted_page = RadialMenuGeometry::calculate(available_geometry, anchor, item_count, fitted_options, page, is_submenu, parent_node_center, parent_origin);
        fitted_page.bounds = geometry_bounds_including_controls(fitted_page, available_geometry, options, node_size);
        return fitted_page;
    }

    RadialLayoutGeometry result;
    auto center = is_submenu && options.submenu_layout != Web::Interaction::RadialSubmenuLayout::Replace
        ? parent_node_center
        : anchor;
    // A press at the very edge can put the center action partly outside the viewport. Move only that center control
    // into reach; the original press anchor remains available to the widget for its tether.
    auto center_limit_x = std::min(std::max(0.0, std::max(options.dead_zone, 16.0) + 4.0), available_geometry.width() / 2.0);
    auto center_limit_y = std::min(std::max(0.0, std::max(options.dead_zone, 16.0) + 4.0), available_geometry.height() / 2.0);
    center.setX(std::clamp(center.x(), available_geometry.left() + center_limit_x, available_geometry.right() - center_limit_x));
    center.setY(std::clamp(center.y(), available_geometry.top() + center_limit_y, available_geometry.bottom() - center_limit_y));
    auto center_rect = center_action_rect(center, options);
    if (!available_geometry.contains(center_rect))
        return result;
    result.center = center;

    auto minimum_center_distance = std::max(options.dead_zone, 16.0) + node_size / 2.0 + 4.0;
    auto label_width = flow_label_width(available_geometry, options, node_size);
    auto spacing = std::max(node_size + target_gutter, options.ring_gap);
    auto horizontal_spacing = options.show_labels ? std::max(spacing, label_width + target_gutter) : spacing;
    auto vertical_spacing = options.show_labels ? std::max(spacing, node_size + 3.0 + 24.0 + 8.0) : spacing;
    auto requested_page_capacity = std::clamp(static_cast<int>(options.items_per_ring) * 3, 1, 72);

    auto outward = is_submenu ? parent_node_center - parent_origin : QPointF {};
    auto outward_length = std::hypot(outward.x(), outward.y());
    auto preferred_angle = options.start_angle;
    if (outward_length > 0.001 && options.submenu_layout != Web::Interaction::RadialSubmenuLayout::Replace)
        preferred_angle = std::atan2(outward.y(), outward.x()) * 180.0 / pi;

    QVector<FlowCandidate> packed_slots;
    auto display_diagonal = std::hypot(available_geometry.width(), available_geometry.height());
    auto smallest_stride = std::min(horizontal_spacing, vertical_spacing);
    auto maximum_lattice_ring = std::clamp(static_cast<int>(std::ceil(display_diagonal / smallest_stride)) + 3, 8, 128);
    auto rotation = (options.clockwise ? 1.0 : -1.0) * options.start_angle * pi / 180.0;
    auto rotation_cosine = std::cos(rotation);
    auto rotation_sine = std::sin(rotation);
    for (int ring = 1; ring <= maximum_lattice_ring && packed_slots.size() < static_cast<qsizetype>(requested_page_capacity); ++ring) {
        QVector<FlowCandidate> ring_candidates;
        auto add_candidate = [&](i32 q, i32 r) {
            // Visible captions need unrotated horizontal rows with enough room for both text and node targets.
            // With labels hidden, rotate the hex lattice itself to honor startAngle geometrically.
            auto x = horizontal_spacing * (q + r / 2.0);
            auto y = vertical_spacing * r;
            if (!options.show_labels) {
                auto rotated_x = x * rotation_cosine - y * rotation_sine;
                auto rotated_y = x * rotation_sine + y * rotation_cosine;
                x = rotated_x;
                y = rotated_y;
            }
            auto candidate_center = center + QPointF(x, y);
            auto offset = candidate_center - center;
            auto distance = std::hypot(offset.x(), offset.y());
            if (distance < minimum_center_distance)
                return;

            QRectF target_rect(candidate_center.x() - node_size / 2.0, candidate_center.y() - node_size / 2.0, node_size, node_size);
            auto caption = caption_rect(target_rect, label_width, options);
            if (!available_geometry.contains(target_rect) || (options.show_labels && !available_geometry.contains(caption)))
                return;
            if (options.show_labels && label_width > 0 && caption.adjusted(-4, -4, 4, 4).intersects(center_rect))
                return;

            auto angle = std::atan2(offset.y(), offset.x()) * 180.0 / pi;
            ring_candidates.append({ candidate_center, target_rect, caption, distance, angle });
        };
        Web::Interaction::radial_for_each_lattice_cell(ring, &add_candidate, [](void* context, i32 q, i32 r) {
            (*static_cast<decltype(add_candidate)*>(context))(q, r);
        });

        std::stable_sort(ring_candidates.begin(), ring_candidates.end(), [&](auto const& a, auto const& b) {
            auto a_angle = angular_progress(a.angle, preferred_angle, options.clockwise);
            auto b_angle = angular_progress(b.angle, preferred_angle, options.clockwise);
            if (a_angle != b_angle)
                return a_angle < b_angle;
            return a.distance < b.distance;
        });

        for (auto const& candidate : ring_candidates) {
            auto overlaps_existing = std::any_of(packed_slots.begin(), packed_slots.end(), [&](auto const& existing) {
                return candidate_footprints_overlap(candidate, existing, options, node_size, label_width);
            });
            if (overlaps_existing)
                continue;
            packed_slots.append(candidate);
            if (packed_slots.size() == static_cast<qsizetype>(requested_page_capacity))
                break;
        }
    }

    if (packed_slots.isEmpty())
        return {};

    // Page capacity counts only nodes and captions that fit the display; the entire center action is retained too.
    result.page_size = static_cast<int>(packed_slots.size());
    auto page_count = std::max(1, (item_count + result.page_size - 1) / result.page_size);
    page = std::clamp(page, 0, page_count - 1);
    result.first_visible_index = page * result.page_size;
    auto visible_count = std::min(result.page_size, item_count - result.first_visible_index);

    auto bounds = center_rect;
    for (int index = 0; index < visible_count; ++index) {
        auto const& slot = packed_slots[index];
        auto angle = std::atan2(slot.center.y() - center.y(), slot.center.x() - center.x()) * 180.0 / pi;
        bounds = bounds.united(slot.node_rect).united(slot.caption_rect);
        result.nodes.append({ result.first_visible_index + index, slot.node_rect, slot.center, angle });
    }
    result.bounds = bounds.intersected(available_geometry);
    return result;
}

// Keep the complete wheel on screen, moving its center inward near an edge.
static RadialLayoutGeometry calculate_true_radial_layout(QRectF safe, QPointF anchor, int item_count,
    Web::Interaction::RadialMenuConfiguration const& options, int /*page*/, bool is_submenu,
    QPointF parent_node_center, QPointF /*parent_origin*/)
{
    RadialLayoutGeometry result;
    if (safe.isEmpty() || item_count <= 0)
        return result;

    // Outer tracks have more circumference. Fill them before scaling the
    // whole wheel, so the command order and every target survive resizing.
    bool hex = options.style == Web::Interaction::RadialMenuStyle::HexRadial;
    auto node_size = std::max(24.0, options.node_size);
    auto spacing = std::max(node_size + target_gutter, options.ring_gap);
    auto first = std::max(is_submenu ? options.ring_gap : options.radius, std::max(options.dead_zone, 16.0) + node_size / 2 + 8.0);
    auto hex_step = node_size + 4.0;
    auto hex_start = std::max(1.22 * hex_step, options.dead_zone + hex_step / 2 + 4);
    auto direction = options.clockwise ? 1.0 : -1.0;
    auto unit = [&](qreal degrees) {
        auto radians = degrees * pi / 180;
        return QPointF(std::cos(radians), std::sin(radians));
    };
    result.page_size = item_count;
    qreal extent = 0;
    for (int ring = 1, index = 0; index < item_count; ++ring) {
        // Six triangular clusters share a flat-topped footprint. Leave a
        // channel between clusters and fill incomplete rows inside out.
        auto distance = hex ? hex_start + (ring - 1) * hex_step * std::sqrt(3.0) / 2 : first + (ring - 1) * spacing;
        auto capacity = hex ? 6 * ring : std::min(static_cast<int>(options.items_per_ring) * ring, max_separated_items_on_ring(distance, node_size));
        auto remaining = item_count - index;
        auto count = std::min(remaining, std::max(1, capacity));
        // Share the last two tracks instead of stranding one icon on a rim.
        if (!hex && remaining > capacity && remaining < 2 * capacity)
            count = (remaining + 1) / 2;
        for (int i = 0; i < count; ++i, ++index) {
            auto angle = options.start_angle + direction * 360 * i / count;
            auto offset = unit(angle) * distance;
            if (hex) {
                auto arm = count < 6 ? i * 6 / count : i % 6;
                auto slot = i / 6;
                auto lateral = ring % 2 == 0 ? slot / 2 + .5 : static_cast<double>((slot + 1) / 2);
                if (slot % 2)
                    lateral = -lateral;
                auto axis = options.start_angle + 30 + direction * 60 * arm;
                offset = unit(axis) * distance + unit(axis + direction * 90) * (lateral * hex_step);
                angle = std::atan2(offset.y(), offset.x()) * 180 / pi;
            }
            extent = std::max(extent, std::hypot(offset.x(), offset.y()) + (hex ? node_size * 2 / 3 : node_size / 2) + 5);
            result.nodes.append({ index, {}, offset, angle });
        }
    }
    auto scale = std::min(1.0, std::min(safe.width(), safe.height()) / (2 * extent));
    auto radius = std::min(extent * scale, std::min(safe.width(), safe.height()) / 2);
    result.wheel_radius = radius;
    auto preferred = is_submenu ? parent_node_center : anchor;
    result.center = { std::clamp(preferred.x(), safe.left() + radius, safe.right() - radius),
        std::clamp(preferred.y(), safe.top() + radius, safe.bottom() - radius) };
    result.bounds = QRectF(result.center - QPointF(radius, radius), QSizeF(radius * 2, radius * 2));
    for (auto& node : result.nodes) {
        node.target_center = result.center + node.target_center * scale;
        node.rect.setSize(QSizeF(node_size * scale, node_size * scale));
        node.rect.moveCenter(node.target_center);
        if (options.show_labels)
            result.bounds = result.bounds.united(caption_rect(node.rect, options.label_width, options));
    }
    result.bounds = result.bounds.intersected(safe);
    return result;
}

RadialLayoutGeometry RadialMenuGeometry::calculate(QRectF available_geometry, QPointF anchor, int item_count,
    Web::Interaction::RadialMenuConfiguration const& options, int page, bool is_submenu,
    QPointF parent_node_center, QPointF parent_origin)
{
    RadialLayoutGeometry result;
    if (available_geometry.isEmpty() || item_count <= 0)
        return result;

    if (is_true_radial_style(options.style))
        return calculate_true_radial_layout(available_geometry, anchor, item_count, options, page, is_submenu,
            parent_node_center, parent_origin);

    if (options.edge_policy == Web::Interaction::RadialEdgePolicy::Flow)
        return calculate_flow_layout(available_geometry, anchor, item_count, options, page, is_submenu, parent_node_center, parent_origin);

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
