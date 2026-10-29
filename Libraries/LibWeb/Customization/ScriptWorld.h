/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/OwnPtr.h>
#include <AK/String.h>
#include <AK/Utf16View.h>
#include <LibGC/Cell.h>
#include <LibJS/Runtime/Completion.h>
#include <LibWeb/Bindings/WrapperWorld.h>
#include <LibWeb/Export.h>
#include <LibWeb/Forward.h>
#include <LibWeb/WebIDL/ExceptionOr.h>

namespace JS {

class ExecutionContext;
class Realm;

}

namespace Web::Customization {

class WEB_API ScriptWorld final : public GC::Cell {
    GC_CELL(ScriptWorld, GC::Cell);
    GC_DECLARE_ALLOCATOR(ScriptWorld);

public:
    static WebIDL::ExceptionOr<GC::Ref<ScriptWorld>> create(DOM::Document&);

    virtual ~ScriptWorld() override;

    ErrorOr<JS::Completion> run(Utf16View source);
    void detach();
    bool is_detached() const { return m_wrapper_world->is_detached(); }

private:
    ScriptWorld(GC::Ref<DOM::Document>, GC::Ref<HTML::Window>, GC::Ref<JS::Realm>, GC::Ref<Bindings::WrapperWorld>, NonnullOwnPtr<JS::ExecutionContext>);
    virtual void visit_edges(Cell::Visitor&) override;

    GC::Ref<DOM::Document> m_document;
    GC::Ref<HTML::Window> m_window;
    GC::Ref<JS::Realm> m_principal_realm;
    GC::Ref<Bindings::WrapperWorld> m_wrapper_world;
    GC::Ref<JS::Realm> m_realm;
    NonnullOwnPtr<JS::ExecutionContext> m_execution_context;
};

}
