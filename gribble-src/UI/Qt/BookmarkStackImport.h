/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Function.h>
#include <AK/Optional.h>
#include <AK/Vector.h>
#include <UI/Qt/BookmarkStackPlan.h>
#include <LibWebView/TabModel.h>
#include <UI/Qt/BookmarkStore.h>
#include <UI/Qt/SessionStore.h>

namespace Ladybird {

class BookmarkStackImport {
public:
    struct Result {
        WebView::StackId root_stack_id {};
        Vector<WebView::SessionTabId> created_tab_ids;
        Optional<WebView::SessionTabId> activation_candidate {};
        size_t skipped_invalid_urls { 0 };
        Vector<String> diagnostics;
    };

    // Commits all native session rows and stack metadata before publishing one model delta. It
    // does not materialize hosts or activate the returned foreground candidate.
    static ErrorOr<Result> import_folder(WebView::TabModel&, SessionStore&, WebView::SessionWindowId, BookmarkItem::Folder const&, BookmarkStackPlan::OpenMode, Function<bool()> should_cancel = {}, bool use_open_clank_colors = false);
};

}
