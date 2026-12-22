/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibTest/TestCase.h>
#include <UI/Qt/RadialMenuGeometry.h>

#include <QLineF>
#include <cmath>

using namespace Ladybird;
using Web::Interaction::RadialMenuLayout;
using Web::Interaction::RadialMenuConfiguration;
using Web::Interaction::RadialMenuStyle;
using Web::Interaction::RadialSubmenuLayout;

static bool targets_are_separated(RadialLayoutGeometry const& geometry, qreal required_distance)
{
    for (qsizetype i = 0; i < geometry.nodes.size(); ++i) {
        for (qsizetype j = i + 1; j < geometry.nodes.size(); ++j) {
            auto delta = geometry.nodes[i].target_center - geometry.nodes[j].target_center;
            if (std::hypot(delta.x(), delta.y()) + 0.01 < required_distance)
                return false;
        }
    }
    return true;
}

TEST_CASE(root_layouts_keep_visible_targets_separate_and_page_all_actions)
{
    auto safe = QRectF(0, 0, 450, 300);
    auto anchor = QPointF(447, 296);
    auto options = RadialMenuConfiguration {};

    for (auto layout : { RadialMenuLayout::Wheel, RadialMenuLayout::Petals, RadialMenuLayout::Curved, RadialMenuLayout::Spiral }) {
        options.layout = layout;
        Vector<u8> seen;
        for (size_t i = 0; i < 11; ++i)
            seen.append(0);
        auto first_page = RadialMenuGeometry::calculate(safe, anchor, static_cast<int>(seen.size()), options);
        ASSERT(first_page.nodes.size() > 0);
        EXPECT(first_page.nodes.size() < 11); // The narrow edge fits one ring; remaining actions are paged.
        EXPECT(first_page.page_size <= 3 * static_cast<int>(options.items_per_ring));
        EXPECT(targets_are_separated(first_page, options.node_size + 12.0));
        EXPECT(safe.contains(first_page.bounds));
        for (auto const& node : first_page.nodes) {
            EXPECT(safe.contains(node.rect));
            seen[node.item_index] = true;
        }
        for (int page = 1; page < (11 + first_page.page_size - 1) / first_page.page_size; ++page) {
            auto result = RadialMenuGeometry::calculate(safe, anchor, static_cast<int>(seen.size()), options, page);
            EXPECT(safe.contains(result.bounds));
            EXPECT(targets_are_separated(result, options.node_size + 12.0));
            for (auto const& node : result.nodes) {
                EXPECT(safe.contains(node.rect));
                seen[node.item_index] = true;
            }
        }
        for (auto value : seen)
            EXPECT(value);
    }
}

TEST_CASE(paging_preserves_every_native_item_in_order)
{
    auto options = RadialMenuConfiguration {};
    auto safe = QRectF(0, 0, 1200, 800);
    Vector<u8> seen;
    for (size_t i = 0; i < 100; ++i)
        seen.append(0);
    auto first = RadialMenuGeometry::calculate(safe, safe.center(), static_cast<int>(seen.size()), options, 0);
    ASSERT(first.page_size > 0);
    auto page_count = (static_cast<int>(seen.size()) + first.page_size - 1) / first.page_size;
    for (int page = 0; page < page_count; ++page) {
        auto result = RadialMenuGeometry::calculate(safe, safe.center(), static_cast<int>(seen.size()), options, page);
        EXPECT(safe.contains(result.bounds));
        EXPECT(result.nodes.size() <= result.page_size);
        EXPECT(targets_are_separated(result, options.node_size + 12.0));
        for (auto const& node : result.nodes) {
            EXPECT(safe.contains(node.rect));
            EXPECT(node.item_index >= 0 && node.item_index < static_cast<int>(seen.size()));
            seen[node.item_index] = true;
        }
    }
    for (auto value : seen)
        EXPECT(value);
}

TEST_CASE(submenu_prototypes_follow_parent_direction_and_fit_targets)
{
    auto safe = QRectF(0, 0, 900, 700);
    auto parent_origin = QPointF(450, 350);
    auto parent_node = QPointF(560, 350);
    auto options = RadialMenuConfiguration {};
    options.edge_policy = Web::Interaction::RadialEdgePolicy::Fit;
    options.submenu_layout = RadialSubmenuLayout::Fan;
    auto fan = RadialMenuGeometry::calculate(safe, parent_node, 12, options, 0, true, parent_node, parent_origin);
    options.submenu_layout = RadialSubmenuLayout::Rings;
    auto rings = RadialMenuGeometry::calculate(safe, parent_node, 12, options, 0, true, parent_node, parent_origin);
    options.submenu_layout = RadialSubmenuLayout::Replace;
    auto replace = RadialMenuGeometry::calculate(safe, parent_node, 12, options, 0, true, parent_node, parent_origin);

    ASSERT(fan.nodes.size() > 0);
    ASSERT(rings.nodes.size() > 0);
    ASSERT(replace.nodes.size() > 0);
    EXPECT(fan.center.x() > parent_node.x());
    EXPECT(fan.nodes[0].target_center != rings.nodes[0].target_center);
    EXPECT(rings.nodes[0].target_center != replace.nodes[0].target_center);
    for (auto const* geometry : { &fan, &rings, &replace }) {
        EXPECT(safe.contains(geometry->bounds));
        for (auto const& node : geometry->nodes)
            EXPECT(safe.contains(node.rect));
    }

    options.submenu_layout = RadialSubmenuLayout::Fan;
    auto one_item_fan = RadialMenuGeometry::calculate(safe, parent_node, 1, options, 0, true, parent_node, parent_origin);
    ASSERT(one_item_fan.nodes.size() == 1);
    EXPECT(one_item_fan.nodes[0].target_center.x() > parent_node.x());
    EXPECT(std::abs(one_item_fan.nodes[0].target_center.y() - parent_node.y()) < 0.01);
}

TEST_CASE(fit_and_clamp_keep_targets_inside_all_root_layouts)
{
    auto safe = QRectF(0, 0, 450, 300);
    auto options = RadialMenuConfiguration {};
    for (auto layout : { RadialMenuLayout::Wheel, RadialMenuLayout::Petals, RadialMenuLayout::Curved, RadialMenuLayout::Spiral }) {
        options.layout = layout;
        for (auto policy : { Web::Interaction::RadialEdgePolicy::Fit, Web::Interaction::RadialEdgePolicy::Clamp }) {
            options.edge_policy = policy;
            auto result = RadialMenuGeometry::calculate(safe, QPointF(1, 1), 16, options);
            ASSERT(!result.nodes.isEmpty());
            EXPECT(safe.contains(result.bounds));
            EXPECT(targets_are_separated(result, options.node_size + 12.0));
            for (auto const& node : result.nodes)
                EXPECT(safe.contains(node.rect));
        }
    }
}

TEST_CASE(flow_packs_targets_from_the_press_anchor_at_edges_and_pages_all_items)
{
    auto safe = QRectF(0, 0, 450, 300);
    auto options = RadialMenuConfiguration {};
    options.edge_policy = Web::Interaction::RadialEdgePolicy::Flow;
    options.items_per_ring = 6;
    Vector<QPointF> anchors { QPointF(1, 1), QPointF(225, 1), QPointF(449, 1), QPointF(449, 150), QPointF(449, 299), QPointF(1, 299) };

    for (auto anchor : anchors) {
        Vector<u8> seen;
        for (size_t index = 0; index < 37; ++index)
            seen.append(0);
        auto first = RadialMenuGeometry::calculate(safe, anchor, static_cast<int>(seen.size()), options);
        EXPECT(std::abs(first.center.x() - anchor.x()) <= std::max(options.dead_zone, 16.0) + 4.0);
        EXPECT(std::abs(first.center.y() - anchor.y()) <= std::max(options.dead_zone, 16.0) + 4.0);
        ASSERT(first.page_size > 0);
        ASSERT(!first.nodes.isEmpty());
        EXPECT(first.page_size <= static_cast<int>(options.items_per_ring) * 3);
        EXPECT(targets_are_separated(first, options.node_size + 12.0));
        auto center_radius = std::max(options.dead_zone, 16.0);
        QRectF center_rect(first.center.x() - center_radius, first.center.y() - center_radius, center_radius * 2.0, center_radius * 2.0);
        EXPECT(safe.contains(center_rect));
        EXPECT(first.bounds.contains(center_rect));
        auto label_width = std::min(std::max(options.node_size, options.label_width), safe.width() - 8.0);
        Vector<QRectF> captions;
        for (auto const& node : first.nodes) {
            EXPECT(safe.contains(node.rect));
            EXPECT(first.bounds.contains(node.rect));
            if (options.show_labels) {
                QRectF caption(node.rect.center().x() - label_width / 2.0, node.rect.bottom() + 3.0, label_width, 24.0);
                EXPECT(safe.contains(caption));
                EXPECT(first.bounds.contains(caption));
                captions.append(caption.adjusted(-4, -4, 4, 4));
            }
            seen[node.item_index] = 1;
        }
        for (qsizetype i = 0; i < first.nodes.size(); ++i) {
            for (qsizetype j = i + 1; j < first.nodes.size(); ++j) {
                if (!options.show_labels)
                    continue;
                EXPECT(!captions[i].intersects(captions[j]));
                EXPECT(!captions[i].intersects(first.nodes[j].rect));
                EXPECT(!captions[j].intersects(first.nodes[i].rect));
            }
        }
        auto page_count = (static_cast<int>(seen.size()) + first.page_size - 1) / first.page_size;
        for (int page = 1; page < page_count; ++page) {
            auto geometry = RadialMenuGeometry::calculate(safe, anchor, static_cast<int>(seen.size()), options, page);
            EXPECT(std::abs(geometry.center.x() - anchor.x()) <= std::max(options.dead_zone, 16.0) + 4.0);
            EXPECT(std::abs(geometry.center.y() - anchor.y()) <= std::max(options.dead_zone, 16.0) + 4.0);
            EXPECT(targets_are_separated(geometry, options.node_size + 12.0));
            for (auto const& node : geometry.nodes) {
                EXPECT(safe.contains(node.rect));
                seen[node.item_index] = 1;
            }
        }
        for (auto value : seen)
            EXPECT(value);
    }
}

TEST_CASE(flow_submenu_packing_favors_existing_outward_direction)
{
    auto safe = QRectF(0, 0, 450, 300);
    auto parent_origin = QPointF(140, 150);
    auto parent_node = QPointF(225, 150);
    auto options = RadialMenuConfiguration {};
    options.edge_policy = Web::Interaction::RadialEdgePolicy::Flow;
    options.submenu_layout = RadialSubmenuLayout::Fan;
    auto geometry = RadialMenuGeometry::calculate(safe, parent_node, 12, options, 0, true, parent_node, parent_origin);

    ASSERT(!geometry.nodes.isEmpty());
    EXPECT(geometry.center == parent_node);
    EXPECT(geometry.nodes[0].target_center.x() > parent_node.x());
    EXPECT(targets_are_separated(geometry, options.node_size + 12.0));
    for (auto const& node : geometry.nodes)
        EXPECT(safe.contains(node.rect));
}

TEST_CASE(flow_preserves_the_configured_radial_template_when_it_fits)
{
    auto safe = QRectF(0, 0, 1200, 800);
    auto anchor = safe.center();
    auto options = RadialMenuConfiguration {};
    options.edge_policy = Web::Interaction::RadialEdgePolicy::Flow;
    options.layout = RadialMenuLayout::Spiral;
    auto flow = RadialMenuGeometry::calculate(safe, anchor, 4, options);
    options.edge_policy = Web::Interaction::RadialEdgePolicy::Clamp;
    auto legacy = RadialMenuGeometry::calculate(safe, anchor, 4, options);

    ASSERT(flow.nodes.size() == legacy.nodes.size());
    EXPECT(flow.center == anchor);
    for (qsizetype index = 0; index < flow.nodes.size(); ++index)
        EXPECT(flow.nodes[index].target_center == legacy.nodes[index].target_center);
}

TEST_CASE(flow_reflows_a_fitting_template_when_dense_captions_overlap)
{
    auto safe = QRectF(0, 0, 1200, 800);
    auto anchor = safe.center();
    auto options = RadialMenuConfiguration {};
    options.edge_policy = Web::Interaction::RadialEdgePolicy::Flow;
    options.layout = RadialMenuLayout::Wheel;
    options.radius = 110; // The default-sized ring puts adjacent captions closer than their 148px label width.
    options.items_per_ring = 8;
    options.label_width = 148;
    auto flow = RadialMenuGeometry::calculate(safe, anchor, 8, options);
    options.edge_policy = Web::Interaction::RadialEdgePolicy::Clamp;
    auto legacy = RadialMenuGeometry::calculate(safe, anchor, 8, options);

    ASSERT(flow.nodes.size() == legacy.nodes.size());
    bool template_was_reflowed = false;
    for (qsizetype first = 0; first < flow.nodes.size(); ++first) {
        if (flow.nodes[first].target_center != legacy.nodes[first].target_center)
            template_was_reflowed = true;
        auto first_caption = QRectF(flow.nodes[first].rect.center().x() - 74, flow.nodes[first].rect.bottom() + 3, 148, 24);
        for (qsizetype second = first + 1; second < flow.nodes.size(); ++second) {
            auto second_caption = QRectF(flow.nodes[second].rect.center().x() - 74, flow.nodes[second].rect.bottom() + 3, 148, 24);
            EXPECT(!first_caption.adjusted(-4, -4, 4, 4).intersects(second_caption.adjusted(-4, -4, 4, 4)));
            EXPECT(!first_caption.adjusted(-4, -4, 4, 4).intersects(flow.nodes[second].rect));
            EXPECT(!second_caption.adjusted(-4, -4, 4, 4).intersects(flow.nodes[first].rect));
        }
    }
    EXPECT(template_was_reflowed);
}

TEST_CASE(flow_reports_no_slots_for_a_viewport_smaller_than_its_center_control)
{
    auto safe = QRectF(0, 0, 40, 40);
    auto options = RadialMenuConfiguration {};
    options.edge_policy = Web::Interaction::RadialEdgePolicy::Flow;
    auto geometry = RadialMenuGeometry::calculate(safe, safe.center(), 4, options);
    EXPECT(geometry.nodes.isEmpty());
    EXPECT(geometry.page_size == 0);
    EXPECT(geometry.bounds.isEmpty());
}

TEST_CASE(true_radial_keeps_the_complete_wheel_visible_at_the_edge)
{
    auto safe = QRectF(0, 0, 900, 700);
    auto edge = QPointF(safe.left(), safe.center().y());
    RadialMenuConfiguration options;
    for (auto style : { RadialMenuStyle::TrueRadial, RadialMenuStyle::FullTrueRadial }) {
        options.style = style;
        auto centered = RadialMenuGeometry::calculate(safe, safe.center(), 4, options);
        ASSERT(centered.nodes.size() == 4);
        EXPECT(centered.center == safe.center());
        EXPECT(QLineF(centered.center, centered.nodes.first().target_center).length() > 0);
        EXPECT(centered.nodes.first().target_center.y() < centered.center.y());
        EXPECT(centered.nodes.at(2).target_center.y() > centered.center.y());
        EXPECT(RadialMenuGeometry::connection_paths(centered, options).isEmpty());

        auto edge_page = RadialMenuGeometry::calculate(safe, edge, 24, options);
        EXPECT(edge_page.nodes.size() > 1);
        EXPECT(targets_are_separated(edge_page, options.node_size + 12.0));
        for (auto const& node : edge_page.nodes) {
            EXPECT(safe.contains(node.rect));
            EXPECT(QLineF(node.target_center, edge_page.center).length() + options.node_size / 2 <= edge_page.wheel_radius + 0.01);
        }

        EXPECT(edge_page.center.x() >= edge_page.wheel_radius);
        EXPECT(edge_page.nodes.first().target_center.x() > edge_page.nodes.at(6).target_center.x());
        auto parent = QPointF(500, 350);
        auto submenu = RadialMenuGeometry::calculate(safe, safe.center(), 3, options, 0, true, parent, safe.center());
        EXPECT_EQ(submenu.nodes.size(), 3);
        EXPECT(submenu.center == parent);
    }
}

TEST_CASE(connection_paths_follow_layout_and_are_independent_of_window_origin)
{
    RadialMenuConfiguration options;
    options.submenu_curve = 1;
    RadialLayoutGeometry geometry;
    geometry.center = { 130, 80 };
    geometry.nodes.append({ 0, QRectF(210, 60, 40, 40), QPointF(230, 80), 0 });
    geometry.nodes.append({ 1, QRectF(10, 60, 40, 40), QPointF(30, 80), 180 });
    options.layout = RadialMenuLayout::Curved;
    auto curved = RadialMenuGeometry::connection_paths(geometry, options);
    EXPECT_EQ(curved.size(), 2);
    EXPECT(curved.first().currentPosition() == QPointF(100, 0));
    EXPECT(curved.last().currentPosition() == QPointF(-100, 0));

    options.layout = RadialMenuLayout::Wheel;
    auto wheel = RadialMenuGeometry::connection_paths(geometry, options);
    EXPECT_EQ(wheel.size(), 2);
    EXPECT(wheel.first().contains(QPointF(50, 0)));
    EXPECT(!wheel.first().contains(QPointF(-50, 0)));
    auto move = QPointF(-500, 200);
    geometry.center += move;
    for (auto& node : geometry.nodes) {
        node.target_center += move;
        node.rect.translate(move);
    }
    EXPECT(wheel == RadialMenuGeometry::connection_paths(geometry, options));
    options.layout = RadialMenuLayout::Petals;
    EXPECT(RadialMenuGeometry::connection_paths(geometry, options).isEmpty());
}

TEST_CASE(radial_wheels_fit_dense_command_sets_on_one_page)
{
    auto safe = QRectF(0, 0, 800, 600);
    RadialMenuConfiguration options;
    for (auto style : { RadialMenuStyle::TrueRadial, RadialMenuStyle::FullTrueRadial, RadialMenuStyle::HexRadial }) {
        options.style = style;
        for (int count : { 24, 49, 128 }) {
            auto wheel = RadialMenuGeometry::calculate(safe, safe.bottomRight(), count, options);
            EXPECT_EQ(wheel.page_size, count);
            ASSERT(wheel.nodes.size() == count);
            EXPECT(targets_are_separated(wheel, wheel.nodes.first().rect.width()));
            if (style == RadialMenuStyle::HexRadial && count == 24) {
                auto at = [&](int index) { return wheel.nodes[index].target_center; };
                // The top two tips are level. The gap between arms exceeds
                // the pitch between adjacent cells in the same cluster.
                EXPECT(std::abs(at(18).y() - at(23).y()) < 0.01);
                EXPECT(QLineF(at(0), at(1)).length() > QLineF(at(0), at(6)).length());
            }
            for (int i = 0; i < count; ++i) {
                EXPECT_EQ(wheel.nodes[i].item_index, i);
                EXPECT(safe.contains(wheel.nodes[i].rect));
            }
        }
    }
}
