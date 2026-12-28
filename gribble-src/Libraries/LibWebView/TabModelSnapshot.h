/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Optional.h>
#include <AK/Span.h>
#include <AK/String.h>
#include <AK/StringView.h>
#include <AK/Types.h>
#include <AK/Vector.h>
#include <LibWebView/TabModel.h>

namespace Ladybird {

class BookmarkStackImport;

}

namespace WebView {

struct WEBVIEW_API TabModelSnapshotTab {
    TabModelRecord record {};
};

struct WEBVIEW_API TabModelSnapshotStack {
    TabModelStack stack {};
    Vector<ModelItemId> children;
};

struct WEBVIEW_API TabModelSnapshot {
    static constexpr u32 current_version = 1;
    static constexpr size_t maximum_serialized_bytes = 16 * 1024 * 1024;
    static constexpr size_t maximum_nodes = 100'000;
    static constexpr size_t maximum_depth = 64;

    u32 version { current_version };
    SessionWindowId window_id { 0 };
    Vector<ModelItemId> root_children;
    Optional<SessionTabId> selected_tab {};
    Optional<SessionTabId> active_tab {};
    Vector<TabModelSnapshotTab> tabs;
    Vector<TabModelSnapshotStack> stacks;

    static ErrorOr<TabModelSnapshot> capture(TabModel const&, SessionWindowId);
    static ErrorOr<TabModelSnapshot> decode(StringView);
    ErrorOr<String> encode() const;
    ErrorOr<TabModel> restore() const;

private:
    friend class Ladybird::BookmarkStackImport;
    static ErrorOr<TabModelSnapshot> capture_for_import(TabModel const&, SessionWindowId);
};

// The native Qt SessionStore owns ordinary tab rows, order, pin state, URL and history. This
// companion snapshot persists only the additional stack hierarchy and presentation metadata.
struct WEBVIEW_API TabModelStackSnapshotTab {
    LogicalTabIdentity identity;
    Optional<StackId> parent_stack;
    bool keep_awake { false };
    bool muted { false };
    Optional<String> display_title_override;
};

struct WEBVIEW_API TabModelStackSnapshotStack {
    StackId id {};
    Optional<StackId> parent_stack;
    String name;
    String color;
    bool collapsed { false };
    bool keep_awake { false };
    Optional<SessionTabId> last_active_tab;
    Vector<ModelItemId> children;
    bool pinned { false };
};

enum class TabModelStackSnapshotTileAxis : u8 {
    Horizontal,
    Vertical,
};

struct WEBVIEW_API TabModelStackSnapshotTileNode {
    Optional<SessionTabId> tab {};
    Optional<TabModelStackSnapshotTileAxis> axis {};
    u16 ratio_basis_points { 5000 };
    Optional<u32> first_child {};
    Optional<u32> second_child {};
};

struct WEBVIEW_API TabModelStackSnapshotTiling {
    static constexpr u32 current_version = 1;
    // A tile host holds up to this many panes; its binary split tree has at most (2 * panes) - 1 nodes and that depth.
    static constexpr size_t maximum_panes = 64;
    static constexpr size_t maximum_nodes = (2 * maximum_panes) - 1;
    static constexpr size_t maximum_depth = maximum_panes - 1;
    u32 version { current_version };
    SessionTabId focused_tab { 0 };
    u32 root_node { 0 };
    Vector<TabModelStackSnapshotTileNode> nodes;
};

struct WEBVIEW_API TabModelStackSnapshot {
    static constexpr u32 current_version = 2;
    static constexpr size_t maximum_serialized_bytes = 16 * 1024 * 1024;

    u32 version { current_version };
    SessionWindowId window_id { 0 };
    Vector<ModelItemId> root_children;
    Vector<TabModelStackSnapshotTab> tabs;
    Vector<TabModelStackSnapshotStack> stacks;
    Optional<TabModelStackSnapshotTiling> tiling;

    static ErrorOr<TabModelStackSnapshot> from_snapshot(TabModelSnapshot const&, ReadonlySpan<LogicalTabIdentity>);
    static ErrorOr<TabModelStackSnapshot> decode(StringView);
    ErrorOr<String> encode() const;
    ErrorOr<Vector<SessionTabId>> ordered_tab_ids() const;
    ErrorOr<TabModelSnapshot> apply_to(TabModelSnapshot, ReadonlySpan<LogicalTabIdentity>) const;
};

}
