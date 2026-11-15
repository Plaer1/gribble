/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/HashTable.h>
#include <AK/Optional.h>
#include <AK/OwnPtr.h>
#include <AK/String.h>
#include <AK/Vector.h>
#include <LibGC/Cell.h>
#include <LibWeb/Customization/ScriptWorld.h>
#include <LibWeb/Export.h>
#include <LibWebCommon/Customization/URLMatcher.h>
#include <LibWebCommon/Customization/DocumentScriptDescriptors.h>

namespace Web::DOM {

class Document;

}

namespace Web::Customization {

enum class DocumentScriptRunStage : u8 {
    Start,
    End,
    Idle,
};

struct WEB_API DocumentScriptDescriptor {
    String installation_id;
    u32 revision { 0 };
    String source;
    URLMatcherPatterns patterns;
    DocumentScriptRunStage stage { DocumentScriptRunStage::Start };
    i64 order { 0 };
    // Browser-issued GM runtime payload; empty when the script receives no GM API surface.
    String gm {};
    bool needs_values { false };
    bool values_snapshot_present { false };
    Vector<WireDocumentScriptStoredValue> values {};
};

struct WEB_API DocumentScriptDiagnostic {
    String installation_id;
    u32 revision { 0 };
    DocumentScriptRunStage stage { DocumentScriptRunStage::Start };
    String code;
};

// Per-document scheduler foundation. It does not load source, fetch dependencies, or
// issue privileged capabilities; its caller supplies already-reviewed descriptors.
class WEB_API DocumentScriptRuntime final : public GC::Cell {
    GC_CELL(DocumentScriptRuntime, GC::Cell);
    GC_DECLARE_ALLOCATOR(DocumentScriptRuntime);

public:
    static constexpr size_t maximum_descriptors = 256;
    static constexpr size_t maximum_source_bytes = 2 * 1024 * 1024;
    static constexpr size_t maximum_total_source_bytes = 16 * 1024 * 1024;
    static constexpr size_t maximum_diagnostics = maximum_descriptors;

    static ErrorOr<GC::Ref<DocumentScriptRuntime>> create(DOM::Document&, Vector<DocumentScriptDescriptor>);

    virtual ~DocumentScriptRuntime() override;

    ErrorOr<void> run_stage(DocumentScriptRunStage);
    void revoke_installation(StringView installation_id, StringView installation_incarnation);
    bool has_installation(StringView installation_id) const;
    void detach();
    bool is_detached() const { return m_is_detached; }
    ReadonlySpan<DocumentScriptDiagnostic const> diagnostics() const { return m_diagnostics; }

private:
    struct Entry {
        Entry(DocumentScriptDescriptor&&, URLMatcher&&, size_t input_index);

        String installation_id;
        String installation_incarnation;
        u32 revision { 0 };
        String source;
        OwnPtr<URLMatcher> matcher;
        DocumentScriptRunStage stage { DocumentScriptRunStage::Start };
        i64 order { 0 };
        String gm;
        bool needs_values { false };
        bool values_snapshot_present { false };
        Vector<WireDocumentScriptStoredValue> values {};
        size_t input_index { 0 };
        GC::Ptr<ScriptWorld> world;
        bool attempted { false };
        bool revoked { false };
    };

    explicit DocumentScriptRuntime(GC::Ref<DOM::Document>, Vector<Entry>);
    virtual void visit_edges(Cell::Visitor&) override;

    bool document_is_active() const;
    void append_diagnostic(StringView installation_id, u32 revision, DocumentScriptRunStage, StringView code);

    GC::Ref<DOM::Document> m_document;
    Vector<Entry> m_entries;
    Vector<DocumentScriptDiagnostic> m_diagnostics;
    u8 m_next_stage_index { 0 };
    bool m_stage_is_running { false };
    bool m_is_detached { false };
};

WEB_API ErrorOr<String> serialize_document_script_execution_diagnostics(DocumentScriptRunStage, ReadonlySpan<DocumentScriptDiagnostic const>);

}
