/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Optional.h>
#include <AK/String.h>
#include <AK/StringView.h>
#include <AK/Types.h>
#include <AK/Vector.h>
#include <LibWebView/TabModel.h>

namespace WebView {

class BookmarkStackImport;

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
    friend class BookmarkStackImport;
    static ErrorOr<TabModelSnapshot> capture_for_import(TabModel const&, SessionWindowId);
};

}
