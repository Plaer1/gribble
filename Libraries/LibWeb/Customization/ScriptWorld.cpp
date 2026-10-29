/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibGC/Heap.h>
#include <LibJS/Runtime/ExecutionContext.h>
#include <LibJS/Runtime/VM.h>
#include <LibWeb/Bindings/HostDefined.h>
#include <LibWeb/Bindings/Intrinsics.h>
#include <LibWeb/Bindings/MainThreadVM.h>
#include <LibWeb/Bindings/PrincipalHostDefined.h>
#include <LibWeb/Bindings/Wrappable.h>
#include <LibWeb/Bindings/WrapperWorld.h>
#include <LibWeb/Customization/ScriptWorld.h>
#include <LibWeb/DOM/Document.h>
#include <LibWeb/HTML/BrowsingContext.h>
#include <LibWeb/HTML/LocalNavigable.h>
#include <LibWeb/HTML/Scripting/ClassicScript.h>
#include <LibWeb/HTML/Scripting/Environments.h>
#include <LibWeb/HTML/Window.h>
#include <LibWeb/HTML/WindowProxy.h>

namespace Web::Customization {

GC_DEFINE_ALLOCATOR(ScriptWorld);

ScriptWorld::ScriptWorld(GC::Ref<DOM::Document> document, GC::Ref<HTML::Window> window, GC::Ref<JS::Realm> principal_realm, GC::Ref<Bindings::WrapperWorld> wrapper_world, NonnullOwnPtr<JS::ExecutionContext> execution_context)
    : m_document(document)
    , m_window(window)
    , m_principal_realm(principal_realm)
    , m_wrapper_world(wrapper_world)
    , m_realm(*execution_context->realm)
    , m_execution_context(move(execution_context))
{
}

ScriptWorld::~ScriptWorld() = default;

void ScriptWorld::visit_edges(Cell::Visitor& visitor)
{
    Base::visit_edges(visitor);
    visitor.visit(m_document);
    visitor.visit(m_window);
    visitor.visit(m_principal_realm);
    visitor.visit(m_wrapper_world);
    visitor.visit(m_realm);
    m_execution_context->visit_edges(visitor);
}

WebIDL::ExceptionOr<GC::Ref<ScriptWorld>> ScriptWorld::create(DOM::Document& document)
{
    auto window = document.window();
    auto browsing_context = document.browsing_context();
    if (!document.is_fully_active() || !window || !browsing_context)
        return WebIDL::SimpleException { WebIDL::SimpleExceptionType::TypeError, "Cannot create a script world for an inactive document"_utf16 };

    auto wrapper_world = GC::Heap::the().allocate<Bindings::WrapperWorld>(Bindings::WrapperWorld::Type::Extension);
    auto execution_context = Bindings::create_a_new_javascript_realm(
        Bindings::main_thread_vm(),
        HTML::CrossOriginIsolationMode::None,
        [&](JS::Realm& realm) -> GC::Ref<JS::Object> {
            return Bindings::create_global_object_wrapper(realm, GC::Ref { *window });
        },
        [&](JS::Realm& realm) -> GC::Ref<JS::Object> {
            return browsing_context->window_proxy_for(*wrapper_world, realm)->object();
        });

    auto& realm = *execution_context->realm;
    auto intrinsics = realm.create<Bindings::Intrinsics>(realm);
    realm.set_host_defined(realm.heap().allocate<Bindings::HostDefined>(intrinsics, *wrapper_world, window->principal_realm()));
    Bindings::cache_global_object_wrapper(realm);

    auto initialization = Bindings::initialize_window_web_interfaces(*window, realm);
    if (initialization.is_exception()) {
        wrapper_world->detach();
        return initialization.exception();
    }

    return GC::Heap::the().allocate<ScriptWorld>(document, *window, window->principal_realm(), *wrapper_world, move(execution_context));
}

ErrorOr<JS::Completion> ScriptWorld::run(Utf16View source)
{
    auto fail = [] { return Error::from_string_literal("Script world is detached or its document is no longer active"); };
    if (m_wrapper_world->is_detached() || !m_document->is_fully_active() || m_document->window().ptr() != m_window.ptr())
        return fail();
    if (&m_window->associated_document() != m_document.ptr())
        return fail();
    auto navigable = m_document->navigable();
    if (!navigable || navigable->active_document().ptr() != m_document.ptr())
        return fail();

    auto filename = ByteString("userscript-world.js");
    auto script_result = HTML::ClassicScript::create_in_isolated_world(move(filename), source, m_document->relevant_settings_object(), *m_realm, m_document->base_url());
    if (script_result.is_error())
        return Error::from_string_literal("Could not create a script in the isolated world");
    return script_result.release_value()->run(HTML::ClassicScript::RethrowErrors::Yes);
}

void ScriptWorld::detach()
{
    if (!m_wrapper_world->is_detached()) {
        m_window->clear_timers_for_world(*m_wrapper_world);
        m_wrapper_world->detach();
    }
}

}
