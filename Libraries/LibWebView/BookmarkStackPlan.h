/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Function.h>
#include <AK/Optional.h>
#include <AK/String.h>
#include <AK/Vector.h>
#include <LibURL/URL.h>
#include <LibWebView/BookmarkStore.h>
#include <LibWebView/Export.h>

namespace WebView {

class WEBVIEW_API BookmarkStackPlan {
public:
    enum class OpenMode : u8 {
        Foreground,
        Background,
    };

    struct Node {
        enum class Kind : u8 {
            Folder,
            Bookmark,
        };

        Kind kind { Kind::Folder };
        Optional<size_t> parent_index {};
        String title {};
        URL::URL url {};
    };

    struct Plan {
        Vector<Node> nodes;
        Optional<size_t> activation_candidate;
        size_t skipped_invalid_urls { 0 };
        Vector<String> diagnostics;
    };

    // Returns an owned flat snapshot. Cancellation or a budget violation returns an error without a partial plan.
    static ErrorOr<Plan> build(BookmarkItem::Folder const&, OpenMode, Function<bool()> should_cancel = {});
};

}
