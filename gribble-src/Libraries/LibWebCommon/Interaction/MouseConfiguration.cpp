/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibWebCommon/Interaction/MouseConfiguration.h>

#include <AK/Function.h>
#include <AK/HashTable.h>
#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/JsonValue.h>
#include <AK/StdLibExtras.h>
#include <LibURL/Parser.h>
#include <LibWebCommon/RustFFI.h>

#include <cmath>

namespace Web::Interaction {

void radial_for_each_lattice_cell(i32 ring, void* context, void (*visit)(void*, i32, i32))
{
    FFI::radial_for_each_lattice_cell(ring, context, visit);
}


static Error invalid_configuration()
{
    return Error::from_string_literal("Invalid mouse configuration");
}

static StringView mode_name(MouseInteractionMode value)
{
    switch (value) {
    case MouseInteractionMode::Native: return "native"sv;
    case MouseInteractionMode::Gestures: return "gestures"sv;
    case MouseInteractionMode::Radial: return "radial"sv;
    case MouseInteractionMode::Combined: return "combined"sv;
    }
    VERIFY_NOT_REACHED();
}

static Optional<MouseInteractionMode> parse_mode(StringView value)
{
    if (value == "native"sv) return MouseInteractionMode::Native;
    if (value == "gestures"sv) return MouseInteractionMode::Gestures;
    if (value == "radial"sv) return MouseInteractionMode::Radial;
    if (value == "combined"sv) return MouseInteractionMode::Combined;
    return {};
}

static StringView view_mode_name(RadialMenuViewMode value)
{
    switch (value) {
    case RadialMenuViewMode::IconsLabels: return "icons-labels"sv;
    case RadialMenuViewMode::Icons: return "icons"sv;
    case RadialMenuViewMode::Labels: return "labels"sv;
    }
    VERIFY_NOT_REACHED();
}

static Optional<RadialMenuViewMode> parse_view_mode(StringView value)
{
    if (value == "icons-labels"sv) return RadialMenuViewMode::IconsLabels;
    if (value == "icons"sv) return RadialMenuViewMode::Icons;
    if (value == "labels"sv) return RadialMenuViewMode::Labels;
    return {};
}

#define ENUM_CODEC(name, type, ...) \
    static StringView name##_name(type value) \
    { \
        switch (value) { __VA_ARGS__ } \
        VERIFY_NOT_REACHED(); \
    }

ENUM_CODEC(layout, RadialMenuLayout,
    case RadialMenuLayout::Wheel: return "wheel"sv;
    case RadialMenuLayout::Petals: return "petals"sv;
    case RadialMenuLayout::Curved: return "curved"sv;
    case RadialMenuLayout::Spiral: return "spiral"sv;)
ENUM_CODEC(submenu_layout, RadialSubmenuLayout,
    case RadialSubmenuLayout::Fan: return "fan"sv;
    case RadialSubmenuLayout::Rings: return "rings"sv;
    case RadialSubmenuLayout::Replace: return "replace"sv;)
ENUM_CODEC(selection_mode, RadialSelectionMode,
    case RadialSelectionMode::Hybrid: return "hybrid"sv;
    case RadialSelectionMode::Release: return "release"sv;
    case RadialSelectionMode::Click: return "click"sv;)
ENUM_CODEC(quick_click, RadialQuickClick,
    case RadialQuickClick::Native: return "native"sv;
    case RadialQuickClick::Radial: return "radial"sv;)
ENUM_CODEC(center_action, RadialCenterAction,
    case RadialCenterAction::Back: return "back"sv;
    case RadialCenterAction::Cancel: return "cancel"sv;)
ENUM_CODEC(edge_policy, RadialEdgePolicy,
    case RadialEdgePolicy::Fit: return "fit"sv;
    case RadialEdgePolicy::Clamp: return "clamp"sv;
    case RadialEdgePolicy::Flow: return "flow"sv;)
ENUM_CODEC(native_placement, RadialNativePlacement,
    case RadialNativePlacement::Mixed: return "mixed"sv;
    case RadialNativePlacement::Branch: return "branch"sv;)
ENUM_CODEC(style, RadialMenuStyle,
    case RadialMenuStyle::Web: return "web"sv;
    case RadialMenuStyle::TrueRadial: return "true-radial"sv;
    case RadialMenuStyle::HexRadial: return "hex-radial"sv;
    case RadialMenuStyle::FullTrueRadial: return "full-true-radial"sv;)
#undef ENUM_CODEC

#define ENUM_PARSER(name, type, ...) \
    static Optional<type> parse_##name(StringView value) \
    { \
        __VA_ARGS__ \
        return {}; \
    }

ENUM_PARSER(layout, RadialMenuLayout,
    if (value == "wheel"sv) return RadialMenuLayout::Wheel;
    if (value == "petals"sv) return RadialMenuLayout::Petals;
    if (value == "curved"sv) return RadialMenuLayout::Curved;
    if (value == "spiral"sv) return RadialMenuLayout::Spiral;)
ENUM_PARSER(submenu_layout, RadialSubmenuLayout,
    if (value == "fan"sv) return RadialSubmenuLayout::Fan;
    if (value == "rings"sv) return RadialSubmenuLayout::Rings;
    if (value == "replace"sv) return RadialSubmenuLayout::Replace;)
ENUM_PARSER(selection_mode, RadialSelectionMode,
    if (value == "hybrid"sv) return RadialSelectionMode::Hybrid;
    if (value == "release"sv) return RadialSelectionMode::Release;
    if (value == "click"sv) return RadialSelectionMode::Click;)
ENUM_PARSER(quick_click, RadialQuickClick,
    if (value == "native"sv) return RadialQuickClick::Native;
    if (value == "radial"sv) return RadialQuickClick::Radial;)
ENUM_PARSER(center_action, RadialCenterAction,
    if (value == "back"sv) return RadialCenterAction::Back;
    if (value == "cancel"sv) return RadialCenterAction::Cancel;)
ENUM_PARSER(edge_policy, RadialEdgePolicy,
    if (value == "fit"sv) return RadialEdgePolicy::Fit;
    if (value == "clamp"sv) return RadialEdgePolicy::Clamp;
    if (value == "flow"sv) return RadialEdgePolicy::Flow;)
ENUM_PARSER(native_placement, RadialNativePlacement,
    if (value == "mixed"sv) return RadialNativePlacement::Mixed;
    if (value == "branch"sv) return RadialNativePlacement::Branch;)
ENUM_PARSER(style, RadialMenuStyle,
    if (value == "web"sv) return RadialMenuStyle::Web;
    if (value == "full-web"sv) return RadialMenuStyle::Web;
    if (value == "true-radial"sv) return RadialMenuStyle::TrueRadial;
    if (value == "hex-radial"sv) return RadialMenuStyle::HexRadial;
    if (value == "full-true-radial"sv) return RadialMenuStyle::FullTrueRadial;)
#undef ENUM_PARSER

static StringView entry_kind_name(RadialEntryKind kind)
{
    switch (kind) {
    case RadialEntryKind::Command: return "command"sv;
    case RadialEntryKind::URL: return "url"sv;
    case RadialEntryKind::Submenu: return "submenu"sv;
    }
    VERIFY_NOT_REACHED();
}

static Optional<RadialEntryKind> parse_entry_kind(StringView value)
{
    if (value == "command"sv) return RadialEntryKind::Command;
    if (value == "url"sv) return RadialEntryKind::URL;
    if (value == "submenu"sv) return RadialEntryKind::Submenu;
    return {};
}

static bool valid_command_id(StringView value)
{
    if (value.is_empty() || value.length() > 128)
        return false;
    for (auto ch : value.bytes()) {
        if (!((ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_'))
            return false;
    }
    return true;
}

static bool valid_url_target(StringView value)
{
    if (value.is_empty() || value.length() > 2048)
        return false;
    auto parsed = URL::Parser::basic_parse(value);
    if (!parsed.has_value())
        return false;
    auto scheme = parsed->scheme();
    if (!scheme.is_one_of("http"sv, "https"sv, "about"sv))
        return false;
    if (scheme == "http"sv || scheme == "https"sv)
        return parsed->host().has_value() && !parsed->host()->is_empty_host() && parsed->username().is_empty() && parsed->password().is_empty();
    return true;
}

static ErrorOr<JsonObject> encode_entry(RadialMenuEntry const& entry)
{
    JsonObject object;
    object.set("id"sv, entry.id);
    object.set("kind"sv, entry_kind_name(entry.kind));
    object.set("label"sv, entry.label);
    object.set("command"sv, entry.command);
    object.set("url"sv, entry.url);
    object.set("background"sv, entry.background);
    JsonArray contexts;
    contexts.ensure_capacity(entry.contexts.size());
    for (auto const& context : entry.contexts)
        TRY(contexts.append(context));
    object.set("contexts"sv, move(contexts));
    JsonArray children;
    children.ensure_capacity(entry.children.size());
    for (auto const& child : entry.children)
        TRY(children.append(TRY(encode_entry(child))));
    object.set("children"sv, move(children));
    return object;
}

static ErrorOr<RadialMenuEntry> decode_entry(JsonValue const& value, size_t depth, size_t& count)
{
    if (depth > MAX_RADIAL_MENU_DEPTH || ++count > MAX_RADIAL_MENU_ENTRIES || !value.is_object())
        return invalid_configuration();
    auto const& object = value.as_object();
    auto id = object.get_string("id"sv);
    auto kind_text = object.get_string("kind"sv);
    if (!id.has_value() || !kind_text.has_value())
        return invalid_configuration();
    auto kind = parse_entry_kind(*kind_text);
    if (!kind.has_value())
        return invalid_configuration();

    RadialMenuEntry entry;
    entry.id = *id;
    entry.kind = kind.value();
    auto read_string = [&](StringView key, String& target) -> bool {
        auto field = object.get(key);
        if (!field.has_value()) return true;
        if (!field->is_string()) return false;
        target = field->as_string();
        return true;
    };
    auto read_bool = [&](StringView key, bool& target) -> bool {
        auto field = object.get(key);
        if (!field.has_value()) return true;
        if (!field->is_bool()) return false;
        target = field->as_bool();
        return true;
    };
    if (!read_string("label"sv, entry.label) || !read_string("command"sv, entry.command) || !read_string("url"sv, entry.url) || !read_bool("background"sv, entry.background))
        return invalid_configuration();

    if (auto contexts = object.get("contexts"sv); contexts.has_value()) {
        if (!contexts->is_array() || contexts->as_array().size() > 7)
            return invalid_configuration();
        for (auto const& context_value : contexts->as_array().values()) {
            if (!context_value.is_string())
                return invalid_configuration();
            auto context = context_value.as_string();
            if (!context.is_one_of("all"sv, "page"sv, "link"sv, "image"sv, "media"sv, "editable"sv, "selection"sv))
                return invalid_configuration();
            if (entry.contexts.contains_slow(context))
                return invalid_configuration();
            entry.contexts.append(move(context));
        }
    } else {
        entry.contexts.append(MUST(String::from_utf8("all"sv)));
    }

    if (auto children = object.get("children"sv); children.has_value()) {
        if (!children->is_array() || children->as_array().size() > MAX_RADIAL_MENU_ENTRIES)
            return invalid_configuration();
        entry.children.ensure_capacity(children->as_array().size());
        for (auto const& child_value : children->as_array().values())
            entry.children.append(TRY(decode_entry(child_value, depth + 1, count)));
    }
    return entry;
}

static ErrorOr<void> append_entry_json(JsonArray& array, RadialMenuEntry const& entry)
{
    return array.append(TRY(encode_entry(entry)));
}

MouseConfiguration default_mouse_configuration()
{
    MouseConfiguration configuration;
    auto add_command = [&](StringView id, StringView label, StringView command) {
        RadialMenuEntry entry;
        entry.id = MUST(String::from_utf8(id));
        entry.kind = RadialEntryKind::Command;
        entry.label = MUST(String::from_utf8(label));
        entry.command = MUST(String::from_utf8(command));
        entry.contexts.append(MUST(String::from_utf8("all"sv)));
        configuration.radial.entries.append(move(entry));
    };
    add_command("default-back"sv, "Back"sv, "COMMAND_PAGE_BACK"sv);
    add_command("default-reload"sv, "Reload"sv, "COMMAND_PAGE_REFRESH"sv);
    add_command("default-new-tab"sv, "New tab"sv, "COMMAND_NEW_TAB"sv);
    add_command("default-settings"sv, "Settings"sv, "COMMAND_OPEN_SETTINGS"sv);
    add_command("default-block-site"sv, "Toggle site adblock"sv, "COMMAND_SITE_TOGGLE_CONTENT_BLOCKER"sv);
    add_command("default-reset-zoom"sv, "Reset zoom"sv, "COMMAND_PAGE_ZOOM_RESET"sv);
    return configuration;
}

ErrorOr<void> validate_mouse_configuration(MouseConfiguration const& configuration)
{
    if (configuration.version != 1)
        return invalid_configuration();
    switch (configuration.mode) {
    case MouseInteractionMode::Native:
    case MouseInteractionMode::Gestures:
    case MouseInteractionMode::Radial:
    case MouseInteractionMode::Combined:
        break;
    default:
        return invalid_configuration();
    }
    auto const& radial = configuration.radial;
    switch (radial.quick_click) {
    case RadialQuickClick::Native:
    case RadialQuickClick::Radial:
        break;
    default:
        return invalid_configuration();
    }
    switch (radial.selection_mode) {
    case RadialSelectionMode::Hybrid:
    case RadialSelectionMode::Release:
    case RadialSelectionMode::Click:
        break;
    default:
        return invalid_configuration();
    }
    switch (radial.layout) {
    case RadialMenuLayout::Wheel:
    case RadialMenuLayout::Petals:
    case RadialMenuLayout::Curved:
    case RadialMenuLayout::Spiral:
        break;
    default:
        return invalid_configuration();
    }
    switch (radial.submenu_layout) {
    case RadialSubmenuLayout::Fan:
    case RadialSubmenuLayout::Rings:
    case RadialSubmenuLayout::Replace:
        break;
    default:
        return invalid_configuration();
    }
    switch (radial.center_action) {
    case RadialCenterAction::Back:
    case RadialCenterAction::Cancel:
        break;
    default:
        return invalid_configuration();
    }
    switch (radial.edge_policy) {
    case RadialEdgePolicy::Fit:
    case RadialEdgePolicy::Clamp:
    case RadialEdgePolicy::Flow:
        break;
    default:
        return invalid_configuration();
    }
    switch (radial.style) {
    case RadialMenuStyle::Web:
    case RadialMenuStyle::TrueRadial:
    case RadialMenuStyle::HexRadial:
    case RadialMenuStyle::FullTrueRadial:
        break;
    default:
        return invalid_configuration();
    }
    switch (radial.native_placement) {
    case RadialNativePlacement::Mixed:
    case RadialNativePlacement::Branch:
        break;
    default:
        return invalid_configuration();
    }
    auto in_range = [](double value, double minimum, double maximum) { return std::isfinite(value) && value >= minimum && value <= maximum; };
    if (radial.hold_delay_ms > 1200 || radial.items_per_ring < 4 || radial.items_per_ring > 16 || radial.submenu_delay_ms > 1000)
        return invalid_configuration();
    if (!in_range(radial.radius, 48, 260) || !in_range(radial.node_size, 28, 100) || !in_range(radial.ring_gap, 28, 160) || !in_range(radial.start_angle, -360, 360)
        || !in_range(radial.fan_sweep, 45, 300) || !in_range(radial.submenu_curve, -1, 1) || !in_range(radial.submenu_distance, 48, 300)
        || !in_range(radial.dead_zone, 8, 100) || !in_range(radial.hysteresis, 0, 48) || !in_range(radial.label_width, 72, 240)
        || !in_range(radial.dim_opacity, 0, 0.65) || !in_range(radial.menu_opacity, 0.4, 1) || !in_range(radial.stiffness, 40, 700)
        || !in_range(radial.damping, 1, 70) || !in_range(radial.mass, 0.2, 4) || !in_range(radial.attraction, 0, 1)
        || !in_range(radial.repulsion, 0, 1) || !in_range(radial.hover_scale, 1, 1.6))
        return invalid_configuration();

    HashTable<String> ids;
    size_t count = 0;
    Function<ErrorOr<void>(RadialMenuEntry const&, size_t)> validate_entry = [&](RadialMenuEntry const& entry, size_t depth) -> ErrorOr<void> {
        if (depth > MAX_RADIAL_MENU_DEPTH || ++count > MAX_RADIAL_MENU_ENTRIES || entry.id.is_empty() || entry.id.byte_count() > 64 || entry.label.byte_count() > 80 || ids.contains(entry.id))
            return invalid_configuration();
        ids.set(entry.id);
        if (entry.contexts.is_empty() || entry.contexts.size() > 7)
            return invalid_configuration();
        bool has_all = false;
        HashTable<String> seen_contexts;
        for (auto const& context : entry.contexts) {
            if (!context.is_one_of("all"sv, "page"sv, "link"sv, "image"sv, "media"sv, "editable"sv, "selection"sv) || seen_contexts.contains(context))
                return invalid_configuration();
            seen_contexts.set(context);
            has_all |= context == "all"sv;
        }
        if (has_all && entry.contexts.size() != 1)
            return invalid_configuration();
        switch (entry.kind) {
        case RadialEntryKind::Command:
            if (!valid_command_id(entry.command) || !entry.url.is_empty() || !entry.children.is_empty()) return invalid_configuration();
            break;
        case RadialEntryKind::URL:
            if (!valid_url_target(entry.url.bytes_as_string_view()) || !entry.command.is_empty() || !entry.children.is_empty()) return invalid_configuration();
            break;
        case RadialEntryKind::Submenu:
            if (!entry.command.is_empty() || !entry.url.is_empty()) return invalid_configuration();
            break;
        default:
            return invalid_configuration();
        }
        for (auto const& child : entry.children)
            TRY(validate_entry(child, depth + 1));
        return {};
    };
    for (auto const& entry : radial.entries)
        TRY(validate_entry(entry, 1));
    return {};
}

ErrorOr<String> encode_mouse_configuration(MouseConfiguration const& configuration)
{
    TRY(validate_mouse_configuration(configuration));
    auto const& radial = configuration.radial;
    JsonObject radial_json;
    radial_json.set("holdDelayMs"sv, static_cast<i64>(radial.hold_delay_ms));
    radial_json.set("quickClick"sv, quick_click_name(radial.quick_click));
    radial_json.set("selectionMode"sv, selection_mode_name(radial.selection_mode));
    radial_json.set("includeChromeMenus"sv, radial.include_chrome_menus);
    radial_json.set("style"sv, style_name(radial.style));
    radial_json.set("layout"sv, layout_name(radial.layout));
    radial_json.set("submenuLayout"sv, submenu_layout_name(radial.submenu_layout));
    radial_json.set("radius"sv, radial.radius);
    radial_json.set("nodeSize"sv, radial.node_size);
    radial_json.set("ringGap"sv, radial.ring_gap);
    radial_json.set("itemsPerRing"sv, static_cast<i64>(radial.items_per_ring));
    radial_json.set("startAngle"sv, radial.start_angle);
    radial_json.set("clockwise"sv, radial.clockwise);
    radial_json.set("fanSweep"sv, radial.fan_sweep);
    radial_json.set("submenuCurve"sv, radial.submenu_curve);
    radial_json.set("submenuDistance"sv, radial.submenu_distance);
    radial_json.set("submenuDelayMs"sv, static_cast<i64>(radial.submenu_delay_ms));
    radial_json.set("deadZone"sv, radial.dead_zone);
    radial_json.set("hysteresis"sv, radial.hysteresis);
    radial_json.set("centerAction"sv, center_action_name(radial.center_action));
    radial_json.set("edgePolicy"sv, edge_policy_name(radial.edge_policy));
    radial_json.set("nativePlacement"sv, native_placement_name(radial.native_placement));
    radial_json.set("hoverRingLabels"sv, radial.hover_ring_labels);
    radial_json.set("viewMode"sv, view_mode_name(radial.view_mode));
    radial_json.set("showConnections"sv, radial.show_connections);
    radial_json.set("showLabels"sv, radial.view_mode != RadialMenuViewMode::Icons);
    radial_json.set("labelWidth"sv, radial.label_width);
    radial_json.set("showDisabled"sv, radial.show_disabled);
    radial_json.set("dimOpacity"sv, radial.dim_opacity);
    radial_json.set("menuOpacity"sv, radial.menu_opacity);
    radial_json.set("motionEnabled"sv, radial.motion_enabled);
    radial_json.set("stiffness"sv, radial.stiffness);
    radial_json.set("damping"sv, radial.damping);
    radial_json.set("mass"sv, radial.mass);
    radial_json.set("attraction"sv, radial.attraction);
    radial_json.set("repulsion"sv, radial.repulsion);
    radial_json.set("hoverScale"sv, radial.hover_scale);
    radial_json.set("animatedHitTargets"sv, radial.animated_hit_targets);
    radial_json.set("respectReducedMotion"sv, radial.respect_reduced_motion);
    radial_json.set("showCustomWhenPageSuppressesMenu"sv, radial.show_custom_when_page_suppresses_menu);
    JsonArray entries;
    entries.ensure_capacity(radial.entries.size());
    for (auto const& entry : radial.entries)
        TRY(append_entry_json(entries, entry));
    radial_json.set("entries"sv, move(entries));

    JsonObject root;
    root.set("version"sv, static_cast<i64>(configuration.version));
    root.set("mode"sv, mode_name(configuration.mode));
    root.set("radial"sv, move(radial_json));
    auto serialized = root.serialized();
    if (serialized.byte_count() > MAX_MOUSE_CONFIGURATION_BYTES)
        return invalid_configuration();
    return serialized;
}

ErrorOr<MouseConfiguration> decode_mouse_configuration(StringView serialized)
{
    if (serialized.length() > MAX_MOUSE_CONFIGURATION_BYTES)
        return invalid_configuration();
    auto parsed = TRY(JsonValue::from_string(serialized));
    if (!parsed.is_object())
        return invalid_configuration();
    auto const& root = parsed.as_object();
    MouseConfiguration configuration = default_mouse_configuration();
    auto version = root.get("version"sv);
    if (version.has_value()) {
        auto stored_version = version->get_integer<i64>();
        if (!stored_version.has_value() || stored_version.value() != 1) return invalid_configuration();
        configuration.version = 1;
    }
    if (auto mode = root.get("mode"sv); mode.has_value()) {
        if (!mode->is_string()) return invalid_configuration();
        auto parsed_mode = parse_mode(mode->as_string());
        if (!parsed_mode.has_value()) return invalid_configuration();
        configuration.mode = parsed_mode.value();
    }
    if (auto radial_value = root.get("radial"sv); radial_value.has_value()) {
        if (!radial_value->is_object()) return invalid_configuration();
        auto const& radial_object = radial_value->as_object();
        RadialMenuConfiguration radial = configuration.radial;
#define READ_U32(field, key) do { if (auto v = radial_object.get_integer<i64>(key); v.has_value()) { if (v.value() < 0 || static_cast<u64>(v.value()) > 4'294'967'295ULL) return invalid_configuration(); radial.field = static_cast<u32>(v.value()); } else if (radial_object.get(key).has_value()) return invalid_configuration(); } while (0)
#define READ_DOUBLE(field, key) do { if (auto v = radial_object.get_double_with_precision_loss(key); v.has_value()) radial.field = v.value(); else if (radial_object.get(key).has_value()) return invalid_configuration(); } while (0)
#define READ_BOOL(field, key) do { if (auto v = radial_object.get_bool(key); v.has_value()) radial.field = v.value(); else if (radial_object.get(key).has_value()) return invalid_configuration(); } while (0)
#define READ_ENUM(field, key, parser) do { if (auto v = radial_object.get_string(key); v.has_value()) { auto parsed_value = parser(*v); if (!parsed_value.has_value()) return invalid_configuration(); radial.field = parsed_value.value(); } else if (radial_object.get(key).has_value()) return invalid_configuration(); } while (0)
        READ_U32(hold_delay_ms, "holdDelayMs"sv);
        READ_ENUM(quick_click, "quickClick"sv, parse_quick_click);
        READ_ENUM(selection_mode, "selectionMode"sv, parse_selection_mode);
        READ_BOOL(include_chrome_menus, "includeChromeMenus"sv);
        READ_ENUM(style, "style"sv, parse_style);
        READ_ENUM(layout, "layout"sv, parse_layout);
        READ_ENUM(submenu_layout, "submenuLayout"sv, parse_submenu_layout);
        READ_DOUBLE(radius, "radius"sv); READ_DOUBLE(node_size, "nodeSize"sv); READ_DOUBLE(ring_gap, "ringGap"sv);
        READ_U32(items_per_ring, "itemsPerRing"sv); READ_DOUBLE(start_angle, "startAngle"sv); READ_BOOL(clockwise, "clockwise"sv);
        READ_DOUBLE(fan_sweep, "fanSweep"sv); READ_DOUBLE(submenu_curve, "submenuCurve"sv); READ_DOUBLE(submenu_distance, "submenuDistance"sv);
        READ_U32(submenu_delay_ms, "submenuDelayMs"sv); READ_DOUBLE(dead_zone, "deadZone"sv); READ_DOUBLE(hysteresis, "hysteresis"sv);
        READ_ENUM(center_action, "centerAction"sv, parse_center_action); READ_ENUM(edge_policy, "edgePolicy"sv, parse_edge_policy);
        READ_ENUM(native_placement, "nativePlacement"sv, parse_native_placement);
        auto legacy_show_labels = radial_object.get_bool("showLabels"sv);
        if (radial_object.get("showLabels"sv).has_value() && !legacy_show_labels.has_value())
            return invalid_configuration();
        if (legacy_show_labels.has_value())
            radial.show_labels = *legacy_show_labels;
        READ_BOOL(hover_ring_labels, "hoverRingLabels"sv);
    READ_BOOL(show_connections, "showConnections"sv);
        if (auto view_mode = radial_object.get_string("viewMode"sv); view_mode.has_value()) {
            auto parsed_view_mode = parse_view_mode(*view_mode);
            if (!parsed_view_mode.has_value())
                return invalid_configuration();
            radial.view_mode = *parsed_view_mode;
        } else if (radial_object.get("viewMode"sv).has_value()) {
            return invalid_configuration();
        } else {
            radial.view_mode = radial.show_labels ? RadialMenuViewMode::IconsLabels : RadialMenuViewMode::Icons;
        }
        radial.show_labels = radial.view_mode != RadialMenuViewMode::Icons;
        READ_DOUBLE(label_width, "labelWidth"sv); READ_BOOL(show_disabled, "showDisabled"sv); READ_DOUBLE(dim_opacity, "dimOpacity"sv);
        READ_DOUBLE(menu_opacity, "menuOpacity"sv); READ_BOOL(motion_enabled, "motionEnabled"sv); READ_DOUBLE(stiffness, "stiffness"sv);
        READ_DOUBLE(damping, "damping"sv); READ_DOUBLE(mass, "mass"sv); READ_DOUBLE(attraction, "attraction"sv); READ_DOUBLE(repulsion, "repulsion"sv);
        READ_DOUBLE(hover_scale, "hoverScale"sv); READ_BOOL(animated_hit_targets, "animatedHitTargets"sv);
        READ_BOOL(respect_reduced_motion, "respectReducedMotion"sv);
        READ_BOOL(show_custom_when_page_suppresses_menu, "showCustomWhenPageSuppressesMenu"sv);
#undef READ_U32
#undef READ_DOUBLE
#undef READ_BOOL
#undef READ_ENUM
        if (auto entries = radial_object.get("entries"sv); entries.has_value()) {
            if (!entries->is_array() || entries->as_array().size() > MAX_RADIAL_MENU_ENTRIES)
                return invalid_configuration();
            radial.entries.clear();
            size_t count = 0;
            for (auto const& entry_value : entries->as_array().values())
                radial.entries.append(TRY(decode_entry(entry_value, 1, count)));
        }
        configuration.radial = move(radial);
    }
    TRY(validate_mouse_configuration(configuration));
    return configuration;
}

}
