/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Function.h>
#include <AK/OwnPtr.h>
#include <LibWebCommon/Interaction/MouseConfiguration.h>
#include <LibWebView/ContextMenuRequest.h>

class QMenu;
class QMouseEvent;

namespace Ladybird {

class WebContentView;

// Owns the delayed right-press decision and the one transient radial presentation for a loaded view.
class RadialMenuController {
    AK_ALLOC_WITH_KMALLOC;

public:
    RadialMenuController(WebContentView&, Function<void(QMouseEvent const&)> send_page_press);
    ~RadialMenuController();

    void reconfigure(Web::Interaction::MouseConfiguration const&);
    bool handle_native_mouse_press(QMouseEvent const&);
    bool handle_native_mouse_move(QMouseEvent const&);
    void commit_pending_press();
    void handle_native_mouse_release(QMouseEvent const&);
    bool take_context_menu(QMenu&, WebView::ContextMenuRequest const&);
    void cancel(bool discard_late_request = false);

private:
    class Impl;
    OwnPtr<Impl> m_impl;
};

}
