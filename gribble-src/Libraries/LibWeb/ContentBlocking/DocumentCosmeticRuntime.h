/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Utf16View.h>
#include <AK/Optional.h>
#include <AK/String.h>
#include <AK/Vector.h>
#include <LibGC/Cell.h>
#include <LibGC/CellAllocator.h>
#include <LibGC/Function.h>
#include <LibWeb/Export.h>
#include <LibWeb/Forward.h>

namespace JS {
class FunctionObject;
}

namespace Web::HTML {
class HTMLScriptElement;
}

namespace Web::Customization {

class ScriptWorld;

}

namespace Web::ContentBlocking {

// Per-document content-blocker work that runs in the page: admitted `+js()` scriptlets in the page's own realm at
// document start, procedural cosmetic filters in an isolated world, and the element picker/zapper overlay.
// The Document owns this cell and detaches it on destruction, which detaches the isolated worlds (and their
// observers and timers) with it.
class WEB_API DocumentCosmeticRuntime final : public GC::Cell {
    GC_CELL(DocumentCosmeticRuntime, GC::Cell);
    GC_DECLARE_ALLOCATOR(DocumentCosmeticRuntime);

public:
    // Called once per document by the HTML parser before it tokenizes, so scriptlets precede author scripts.
    static void start_for_document(DOM::Document&);
    // Applies the admitted literal remove-node-text subset before an inline script's source is captured.
    static void filter_inline_script_before_execution(HTML::HTMLScriptElement&, Utf16View prepared_source);

    enum class PickerMode : u8 {
        // Saves a site-scoped cosmetic rule for a chosen element through the callback.
        Pick,
        // Removes clicked elements from this document only; nothing is stored.
        Zap,
        // Saves a site-scoped selector that gets the new-tab widget card background.
        Background,
        // Saves a site-scoped selector that is color-inverted.
        Invert,
    };
    // `on_picked` receives the picker mode and a string: for Pick a validated `host##selector`
    // cosmetic rule, for Background/Invert a validated CSS selector. It returns whether the browser stored it.
    static ErrorOr<void> start_element_picker(DOM::Document&, PickerMode, Optional<String> browser_ui_font_family, Optional<u8> browser_ui_font_size, GC::Ref<GC::Function<bool(PickerMode, String const&)>> on_picked);

    // Builds the site-scoped filter for a selector picked on the document, or an error if it is unsafe or invalid.
    static ErrorOr<String> filter_for_picked_selector(DOM::Document&, StringView selector);

    void detach();
    void stop_procedural_filters();

private:
    explicit DocumentCosmeticRuntime(DOM::Document&);
    virtual void visit_edges(Cell::Visitor&) override;

    static DocumentCosmeticRuntime& ensure(DOM::Document&);

    GC::Ref<DOM::Document> m_document;
    GC::Ptr<Customization::ScriptWorld> m_procedural_world;
    GC::Ptr<JS::FunctionObject> m_procedural_cleanup_function;
    GC::Ptr<Customization::ScriptWorld> m_picker_world;
    Vector<String> m_pre_execution_script_text_includes;
    size_t m_pre_execution_script_text_bytes_checked { 0 };
    size_t m_pre_execution_script_count_checked { 0 };
    bool m_pre_execution_script_text_incomplete { false };
    bool m_started { false };
};

}
