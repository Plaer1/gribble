/*
 * Copyright (c) 2026-present, the Ladybird developers.
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/String.h>
#include <AK/StringView.h>
#include <LibGC/Cell.h>
#include <LibJS/Forward.h>
#include <LibWeb/Forward.h>

namespace Web {

namespace Customization {

class ScriptWorld;

}

class WebsiteBackground final : public GC::Cell {
    GC_CELL(WebsiteBackground, GC::Cell);
    GC_DECLARE_ALLOCATOR(WebsiteBackground);

public:
    static ErrorOr<GC::Ref<WebsiteBackground>> create(DOM::Document&);

    bool configure(String, bool low_motion);
    void focus_changed();
    void detach();

    DOM::Document const& document() const { return *m_document; }

private:
    WebsiteBackground(DOM::Document&, Customization::ScriptWorld&, JS::FunctionObject&);
    virtual void visit_edges(Visitor&) override;
    bool call_controller(StringView action, String const& preferences = {}, bool low_motion = false);

    GC::Ref<DOM::Document> m_document;
    GC::Ref<Customization::ScriptWorld> m_world;
    GC::Ref<JS::FunctionObject> m_controller;
    String m_preferences;
    bool m_low_motion { false };
};

}
