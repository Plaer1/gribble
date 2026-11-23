/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/JsonObject.h>
#include <AK/Optional.h>
#include <AK/String.h>
#include <LibDevTools/Actors/TabActor.h>
#include <LibDevTools/Forward.h>
#include <LibWebCommon/WebView/ConsoleOutput.h>
#include <LibWebView/WebUI.h>

namespace WebView {

// The browser-owned about:devtools panel. This is the in-app DevTools frontend: it drives the same DevToolsDelegate
// the remote protocol actors use, over the WebUI message bridge. No external client process is involved.
class DevToolsUI final : public WebUI {
    WEB_UI(DevToolsUI);

public:
    virtual ~DevToolsUI() override;

private:
    virtual void register_interfaces() override;

    void send_tabs();
    void bind_tab(DevTools::TabDescription const&);
    void unbind_tab();
    void load_dom_tree();
    void request_node_properties(u64 node_id);
    void serialize_console_output(ConsoleOutput const&, JsonObject& out);

    void initialize(JsonValue const&);
    void select_tab(JsonValue const&);
    void refresh_dom(JsonValue const&);
    void inspect_node(JsonValue const&);
    void highlight_node(JsonValue const&);
    void clear_highlight(JsonValue const&);
    void evaluate(JsonValue const&);
    void start_node_picker(JsonValue const&);
    void stop_node_picker(JsonValue const&);

    DevTools::DevToolsDelegate& delegate() const;

    Optional<DevTools::TabDescription> m_bound_tab;
    u64 m_own_view_id { 0 };
    bool m_node_picker_active { false };
};

}
