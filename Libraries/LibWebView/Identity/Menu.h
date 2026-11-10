/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <LibWebView/Export.h>
#include <LibWebView/Menu.h>

namespace WebView::Identity {

// The quick identity switcher for the active tab: each profile of the identity policy, the native identity, a way back
// to the policy's own choice, and the identity page with the tab's diagnostics. Choosing one reloads only that tab.
WEBVIEW_API Menu& identity_menu();

}
