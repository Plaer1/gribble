/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibTest/TestCase.h>
#include <UI/Qt/RadialMenuGeometry.h>

#include <cmath>

using namespace Ladybird;
using Web::Interaction::RadialMenuLayout;
using Web::Interaction::RadialMenuConfiguration;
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
