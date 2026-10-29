/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Function.h>
#include <AK/Optional.h>
#include <AK/Vector.h>
#include <LibWebView/BookmarkStackPlan.h>
#include <LibWebView/BookmarkStore.h>
#include <LibWebView/Export.h>
#include <LibWebView/SessionStore.h>
#include <LibWebView/TabModel.h>

namespace WebView {

class WEBVIEW_API BookmarkStackImport {
public:
    struct Result {
        StackId root_stack_id {};
        Vector<SessionTabId> created_tab_ids;
        Optional<SessionTabId> activation_candidate {};
        size_t skipped_invalid_urls { 0 };
        Vector<String> diagnostics;
    };

    // Commits all new SessionTabs and the proposed topology before publishing one model delta.
    // It does not materialize hosts or activate the returned foreground candidate.
    static ErrorOr<Result> import_folder(TabModel&, SessionStore&, SessionWindowId, BookmarkItem::Folder const&, BookmarkStackPlan::OpenMode, Function<bool()> should_cancel = {});
};

}
