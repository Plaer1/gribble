/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/String.h>
#include <AK/Vector.h>
#include <LibWebCommon/Export.h>

namespace Web::Interaction {

WEBCOMMON_API void radial_for_each_lattice_cell(i32 ring, void* context, void (*visit)(void*, i32, i32));

enum class MouseInteractionMode : u8 {
    Native,
    Gestures,
    Radial,
    Combined,
};

enum class RadialMenuViewMode : u8 {
    IconsLabels,
    Icons,
    Labels,
};

enum class RadialMenuLayout : u8 {
    Wheel,
    Petals,
    Curved,
    Spiral,
};

enum class RadialSubmenuLayout : u8 {
    Fan,
    Rings,
    Replace,
};

enum class RadialSelectionMode : u8 {
    Hybrid,
    Release,
    Click,
};

enum class RadialQuickClick : u8 {
    Native,
    Radial,
};

enum class RadialNativePlacement : u8 {
    Mixed,
    Branch,
};

enum class RadialCenterAction : u8 {
    Back,
    Cancel,
};

enum class RadialEdgePolicy : u8 {
    Fit,
    Clamp,
    Flow,
};

enum class RadialMenuStyle : u8 {
    Web,
    TrueRadial = 2, // Preserve the previous numeric values for the ring styles.
    FullTrueRadial,
    HexRadial,
};

enum class RadialEntryKind : u8 {
    Command,
    URL,
    Submenu,
};

struct WEBCOMMON_API RadialMenuEntry {
    String id {};
    RadialEntryKind kind { RadialEntryKind::Command };
    String label {};
    String command {};
    String url {};
    bool background { false };
    Vector<String> contexts;
    Vector<RadialMenuEntry> children;
};

struct WEBCOMMON_API RadialMenuConfiguration {
    u32 hold_delay_ms { 220 };
    RadialQuickClick quick_click { RadialQuickClick::Native };
    RadialSelectionMode selection_mode { RadialSelectionMode::Hybrid };
    bool include_chrome_menus { true };
    RadialMenuStyle style { RadialMenuStyle::Web };
    RadialMenuLayout layout { RadialMenuLayout::Petals };
    RadialSubmenuLayout submenu_layout { RadialSubmenuLayout::Fan };
    double radius { 110.0 };
    double node_size { 54.0 };
    double ring_gap { 76.0 };
    u32 items_per_ring { 8 };
    double start_angle { -90.0 };
    bool clockwise { true };
    double fan_sweep { 150.0 };
    double submenu_curve { 0.55 };
    double submenu_distance { 150.0 };
    u32 submenu_delay_ms { 160 };
    double dead_zone { 26.0 };
    double hysteresis { 12.0 };
    RadialCenterAction center_action { RadialCenterAction::Back };
    RadialEdgePolicy edge_policy { RadialEdgePolicy::Flow };
    RadialNativePlacement native_placement { RadialNativePlacement::Mixed };
    RadialMenuViewMode view_mode { RadialMenuViewMode::IconsLabels };
    bool show_connections { true };
    bool show_labels { true };
    bool hover_ring_labels { true };
    double label_width { 148.0 };
    bool show_disabled { true };
    double dim_opacity { 0.12 };
    double menu_opacity { 0.98 };
    bool motion_enabled { true };
    double stiffness { 240.0 };
    double damping { 22.0 };
    double mass { 1.0 };
    double attraction { 0.22 };
    double repulsion { 0.15 };
    double hover_scale { 1.18 };
    bool animated_hit_targets { false };
    bool respect_reduced_motion { true };
    bool show_custom_when_page_suppresses_menu { false };
    Vector<RadialMenuEntry> entries;
};

struct WEBCOMMON_API MouseConfiguration {
    u32 version { 1 };
    MouseInteractionMode mode { MouseInteractionMode::Combined };
    RadialMenuConfiguration radial;
};

inline constexpr size_t MAX_MOUSE_CONFIGURATION_BYTES = 64 * 1024;
inline constexpr size_t MAX_RADIAL_MENU_ENTRIES = 128;
inline constexpr size_t MAX_RADIAL_MENU_DEPTH = 8;

WEBCOMMON_API MouseConfiguration default_mouse_configuration();
WEBCOMMON_API ErrorOr<void> validate_mouse_configuration(MouseConfiguration const&);
WEBCOMMON_API ErrorOr<MouseConfiguration> decode_mouse_configuration(StringView);
WEBCOMMON_API ErrorOr<String> encode_mouse_configuration(MouseConfiguration const&);

}
