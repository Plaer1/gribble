/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Utf16String.h>
#include <AK/Vector.h>
#include <LibURL/Origin.h>
#include <LibURL/URL.h>
#include <LibWeb/Export.h>
#include <LibWebCommon/HTML/CrossProcessId.h>
#include <LibWebCommon/HTML/FormControlWitness.h>
#include <LibWebCommon/HTML/FormStructureObservation.h>

namespace Web::DOM {

class Document;

}

namespace Web::HTML {

// This is an observation-only report. It is deliberately not a persistence or
// restoration format, and must not be used as proof that a document can safely
// be discarded.
class WEB_API FormStateObservation {
public:
    enum class Status {
        Complete,
        Unsupported,
        DocumentMismatch,
        LimitExceeded,
    };

    enum class Kind {
        TextValue,
        Checkedness,
        SelectSelection,
    };

    enum class UnsupportedReason {
        None,
        PasswordChanged,
        PasswordControl,
        FileSelection,
        FileControl,
        SensitiveAutocomplete,
        EditableContent,
        FormAssociatedCustomElement,
        AuthorShadowTree,
        UnsupportedFormControl,
        UnsupportedInputType,
    };

    struct Limits {
        size_t max_nodes { 100'000 };
        size_t max_fields { 4'096 };
        size_t max_value_code_units { 1'048'576 };
        size_t max_depth { 256 };
        size_t max_structural_controls { 4'096 };
        size_t max_options_per_select { 10'000 };
        size_t max_total_structural_options { 100'000 };
        size_t max_identity_bytes { 16 * 1024 };
        size_t max_total_structural_code_units { 1'048'576 };
        size_t max_total_locator_components { 1'000'000 };
    };

    struct ExpectedDocument {
        CrossProcessId id;
        URL::URL url;
        URL::Origin origin { URL::Origin::create_opaque() };
    };

    using StructuralOption = FormOptionWitness;
    using StructuralControl = FormControlWitness;

    struct StructuralRoster {
        Status status { Status::Complete };
        UnsupportedReason unsupported_reason { UnsupportedReason::None };
        CrossProcessId document_id {};
        URL::URL document_url {};
        Optional<URL::Origin> document_origin {};
        size_t visited_node_count { 0 };
        Vector<FormControlWitness> controls {};
    };

    struct CaptureRoster {
        Status status { Status::DocumentMismatch };
        UnsupportedReason unsupported_reason { UnsupportedReason::None };
        CrossProcessId document_id {};
        URL::URL document_url {};
        Optional<URL::Origin> document_origin {};
        size_t visited_node_count { 0 };
        Vector<Web::HTML::FormStructureObservation::CapturedControl> controls {};
    };

    struct Field {
        size_t tree_order_index { 0 };
        Kind kind { Kind::TextValue };
        Utf16String value {};
        bool checked { false };
        bool indeterminate { false };
        Vector<size_t> selected_option_indexes {};
    };

    struct ActivitySummary {
        Status status { Status::DocumentMismatch };
        UnsupportedReason unsupported_reason { UnsupportedReason::None };
        CrossProcessId document_id {};
        bool has_dirty_fields { false };
    };

    Status status { Status::Complete };
    UnsupportedReason unsupported_reason { UnsupportedReason::None };
    CrossProcessId document_id {};
    size_t visited_node_count { 0 };
    Vector<Field> fields {};
    bool has_dirty_fields { false };

    static FormStateObservation observe(DOM::Document const&, CrossProcessId expected_document_id);
    static FormStateObservation observe(DOM::Document const&, CrossProcessId expected_document_id, Limits);
    static ActivitySummary observe_activity(DOM::Document const&, CrossProcessId expected_document_id, Limits);
    static StructuralRoster observe_structure(DOM::Document const&, ExpectedDocument const&);
    static StructuralRoster observe_structure(DOM::Document const&, ExpectedDocument const&, Limits);
    static CaptureRoster capture_state(DOM::Document const&, ExpectedDocument const&, Limits);

private:
    static FormStateObservation observe_impl(DOM::Document const&, CrossProcessId expected_document_id, Limits, bool activity_only);
    static StructuralRoster observe_structure_impl(DOM::Document const&, ExpectedDocument const&, Limits, Vector<Web::HTML::FormStructureObservation::CapturedControl>*);
};

}
