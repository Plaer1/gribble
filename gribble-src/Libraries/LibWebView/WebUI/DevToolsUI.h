/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/JsonObject.h>
#include <AK/Optional.h>
#include <AK/String.h>
#include <AK/Vector.h>
#include <LibDevTools/Actors/TabActor.h>
#include <LibDevTools/Forward.h>
#include <LibWebCommon/WebView/ConsoleOutput.h>
#include <LibWebView/WebUI.h>
#include <LibHTTP/Cookie/Cookie.h>

namespace WebView {

// The browser-owned about:devtools panel. This is the in-app DevTools frontend: it drives the same DevToolsDelegate
// the remote protocol actors use, over the WebUI message bridge. No external client process is involved.
class DevToolsUI final : public WebUI {
    WEB_UI(DevToolsUI);

public:
    virtual ~DevToolsUI() override;

private:
    virtual void register_interfaces() override;

    void register_target_interface(StringView, Interface);
    void register_storage_edits();
    void clear_storage_state();
    u64 m_storage_listener { 0 };
    u64 m_idb_listener { 0 };
    Vector<HTTP::Cookie::Cookie> m_visible_cookies;
    void register_dom_edits();
    u64 m_dom_listener { 0 };
    void register_console_edits();
    void send_target();
    u64 m_generation { 0 };
    u64 m_navigation_listener { 0 };
    u64 m_close_listener { 0 };
    bool m_navigating { false };
    void send_tabs();
    void bind_tab(DevTools::TabDescription const&);
    void unbind_tab();
    void load_dom_tree();
    void request_node_properties(u64 node_id);
    void serialize_console_output(ConsoleOutput const&, JsonObject& out);
    void handle_internal_console_payload(String const& text);

    void initialize(JsonValue const&);
    void select_tab(JsonValue const&);
    void refresh_dom(JsonValue const&);
    void inspect_node(JsonValue const&);
    enum class NodeEdit { Attribute, Text };
    void edit_dom_node(JsonValue const&, NodeEdit);
    void highlight_node(JsonValue const&);
    void clear_highlight(JsonValue const&);
    void evaluate(JsonValue const&);
    void start_node_picker(JsonValue const&);
    void stop_node_picker(JsonValue const&);

    // Application/storage page.
    void load_manifest(JsonValue const&);
    void load_cookies(JsonValue const&);
    void load_storage(JsonValue const&);
    void load_indexed_db(JsonValue const&);

    // Style editor page.
    void load_style_sheets(JsonValue const&);
    void load_style_sheet_source(JsonValue const&);

    // Sources/debugger page.
    void attach_debugger(JsonValue const&);
    void detach_debugger(JsonValue const&);
    void configure_debugger(JsonValue const&);
    void load_sources(JsonValue const&);
    void load_resource_list(JsonValue const&);
    void load_source(JsonValue const&);
    void set_breakpoint(JsonValue const&);
    void remove_breakpoint(JsonValue const&);
    void resume_debugger(JsonValue const&);
    void interrupt_debugger(JsonValue const&);
    void evaluate_in_frame(JsonValue const&);
    void retrieve_environments(JsonValue const&);
    void expand_object(JsonValue const&);

    // 'Inspect Element' in the page context menu lands in the open panel; listeners go on every
    // inspectable tab so the item is offered wherever the user right-clicks.
    void register_inspect_listeners();
    void unregister_inspect_listeners();

    DevTools::DevToolsDelegate& delegate() const;

    Optional<DevTools::TabDescription> m_bound_tab;
    Vector<u64> m_inspect_listener_tab_ids;
    u64 m_node_properties_request { 0 };
    u64 m_style_sheet_request { 0 };
    bool can_inspect(DevTools::TabDescription const&) const;
    String m_owner;
    u64 m_own_view_id { 0 };
    bool m_node_picker_active { false };
    bool m_debugger_attached { false };
};

}
