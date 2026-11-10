/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/HashMap.h>
#include <AK/Optional.h>
#include <AK/Utf16String.h>
#include <LibWebCommon/Customization/DocumentScriptDescriptors.h>
#include <LibWebCommon/Export.h>
#include <LibWebCommon/HTML/CrossProcessId.h>

namespace Web::Customization {

struct WEBCOMMON_API PendingDocumentScriptSnapshot {
    HTML::CrossProcessId document_id;
    HTML::CrossProcessId navigable_id;
    Utf16String navigation_id;
    Vector<WireDocumentScriptDescriptor> descriptors;
    Vector<WireDocumentScriptValueSet> value_sets;
    Vector<WireDocumentScriptSnapshotIssue> issues;
    size_t retained_bytes { 0 };
};

struct WEBCOMMON_API PendingDocumentScriptSnapshotAdmission {
    enum class Result {
        Stored,
        DuplicateDocumentId,
        RejectedCapacity,
    };

    Result result { Result::RejectedCapacity };
    Vector<WireDocumentScriptSnapshotIssue> issues_to_report;
};

// Holds only decoded pending snapshots. Retained-byte accounting adds encoded payload
// lengths to decoded string payload lengths as a bounded admission proxy. It does not
// estimate exact allocator/container/object overhead.
class WEBCOMMON_API PendingDocumentScriptSnapshotCache {
public:
    static constexpr size_t default_maximum_entries = 8;
    static constexpr size_t default_maximum_retained_bytes = 64 * 1024 * 1024;
    static constexpr size_t maximum_installation_incarnation_entries = 10'000;

    explicit PendingDocumentScriptSnapshotCache(size_t maximum_entries = default_maximum_entries,
        size_t maximum_retained_bytes = default_maximum_retained_bytes)
        : m_maximum_entries(maximum_entries)
        , m_maximum_retained_bytes(maximum_retained_bytes)
    {
    }

    PendingDocumentScriptSnapshotAdmission admit(HTML::CrossProcessId document_id,
        HTML::CrossProcessId navigable_id,
        Utf16String navigation_id,
        Vector<WireDocumentScriptDescriptor>&& descriptors,
        Vector<WireDocumentScriptValueSet>&& value_sets,
        Vector<WireDocumentScriptSnapshotIssue>&& issues,
        size_t encoded_descriptor_bytes,
        size_t encoded_sidecar_bytes);

    // A browser-issued incarnation barrier removes stale descriptors already waiting
    // for document creation and rejects stale snapshots admitted afterward. Empty
    // incarnation records a removed installation until a later explicit incarnation.
    bool set_installation_incarnation(StringView installation_id, String incarnation);

    Optional<PendingDocumentScriptSnapshot> take(HTML::CrossProcessId document_id);
    bool discard(HTML::CrossProcessId document_id);
    Optional<PendingDocumentScriptSnapshot> discard_and_take(HTML::CrossProcessId document_id);
    Vector<PendingDocumentScriptSnapshot> take_for_navigation(HTML::CrossProcessId navigable_id, Utf16String const& navigation_id);
    size_t remove_for_navigation(HTML::CrossProcessId navigable_id, Utf16String const& navigation_id);

    size_t size() const { return m_entries.size(); }
    size_t retained_bytes() const { return m_retained_bytes; }
    size_t maximum_entries() const { return m_maximum_entries; }
    size_t maximum_retained_bytes() const { return m_maximum_retained_bytes; }

private:
    void remove_entry(HTML::CrossProcessId document_id);

    HashMap<HTML::CrossProcessId, PendingDocumentScriptSnapshot> m_entries;
    HashMap<String, String> m_current_installation_incarnations;
    bool m_installation_incarnation_gate_is_saturated { false };
    size_t m_retained_bytes { 0 };
    size_t m_maximum_entries { 0 };
    size_t m_maximum_retained_bytes { 0 };
};

}
