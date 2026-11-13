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
