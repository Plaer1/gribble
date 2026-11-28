/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/String.h>
#include <AK/StringView.h>
#include <LibWebView/Export.h>

namespace WebView::ContentBlocking {

// Returns `personal_filters` with a renderer-reported element picker rule appended. The renderer is not trusted:
// the rule must be one `host##selector` line scoped to exactly the page's top-level host, with a plain CSS selector
// (no scriptlet, HTML-filter, exception or procedural syntax). An identical existing rule is not duplicated.
WEBVIEW_API ErrorOr<String> append_picked_cosmetic_filter(StringView personal_filters, StringView filter, StringView page_host);

}
