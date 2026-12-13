/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/Utf16String.h>
#include <AK/String.h>
#include <AK/Utf16View.h>
#include <LibGC/Cell.h>
#include <LibWeb/Bindings/WrapperWorld.h>
#include <LibWebCommon/Customization/DocumentScriptDescriptors.h>
#include <LibWeb/Export.h>
#include <LibWeb/Forward.h>
#include <LibWeb/WebIDL/ExceptionOr.h>

namespace Web::Customization {

class WEB_API ScriptWorld final : public GC::Cell {
    GC_CELL(ScriptWorld, GC::Cell);
    GC_DECLARE_ALLOCATOR(ScriptWorld);

public:
    static WebIDL::ExceptionOr<GC::Ref<ScriptWorld>> create(DOM::Document&);

    virtual ~ScriptWorld() override;

    ErrorOr<GC::Ref<HTML::ClassicScript>> create_script(Utf16View source);
    ErrorOr<bool> run(Utf16View source);
    ErrorOr<Optional<Utf16String>> run_for_string_result(Utf16View source);
    GC::Ref<GC::Cell> world_realm() const { return m_realm; }
    bool is_active() const;
    bool gm_api_revoked() const { return m_gm_api_revoked; }
    double send_request(String const& operation, String const& payload);
    DOM::Document* parse_response_document(String const& body, String const& content_type, String const& final_url);
    bool track_node(DOM::Node&);
    bool track_observer(DOM::MutationObserver&, bool remove);
    void set_dispatcher(WebIDL::CallbackType&);
    HTML::WindowProxy* unsafe_window_proxy() const;
    void detach();
    bool is_detached() const { return m_wrapper_world->is_detached(); }

    // Installs the GM_* / GM.* API surface described by a browser-issued payload into this world.
    // Returns the ordered @require sources that must run before the userscript itself.
    ErrorOr<Vector<String>> install_gm_api(StringView installation_id, StringView gm_payload, ReadonlySpan<WireDocumentScriptStoredValue> stored_values = {});

    // Delivers a browser-originated GM message. An empty token addresses every live world of the
    // installation hosted by the given page (value broadcasts); otherwise only the world holding it.
    static void dispatch_gm_message(Page const&, StringView token, StringView installation_id, StringView payload);

private:
    ScriptWorld(GC::Ref<DOM::Document>, GC::Ref<HTML::Window>, GC::Ref<Bindings::WrapperWorld>, GC::Ref<GC::Cell>);
    virtual void visit_edges(Cell::Visitor&) override;

    GC::Ref<DOM::Document> m_document;
    GC::Ref<HTML::Window> m_window;
    GC::Ref<Bindings::WrapperWorld> m_wrapper_world;
    GC::Ref<GC::Cell> m_realm;
    bool m_allow_unsafe_window { false };

    void deliver_gm_message(StringView payload);
    void revoke_gm_api();
    void clear_gm_owned_dom_state();

    String m_gm_installation_id;
    String m_gm_installation_incarnation;
    String m_gm_token;
    GC::Ptr<WebIDL::CallbackType> m_gm_dispatcher;
    Vector<GC::Ptr<DOM::Node>> m_gm_owned_nodes;
    Vector<GC::Ptr<DOM::MutationObserver>> m_gm_owned_observers;
    bool m_gm_installed { false };
    bool m_gm_api_revoked { false };
};

}
