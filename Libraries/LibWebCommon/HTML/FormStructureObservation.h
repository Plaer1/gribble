/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/Optional.h>
#include <AK/Utf16FlyString.h>
#include <AK/Utf16String.h>
#include <AK/Vector.h>
#include <LibURL/Origin.h>
#include <LibURL/URL.h>
#include <LibWebCommon/Export.h>
#include <LibWebCommon/HTML/CrossProcessId.h>
#include <LibWebCommon/HTML/FormControlWitness.h>
#include <LibWebCommon/HTML/SessionHistoryEntryIdentity.h>
#include <LibWebCommon/Page/PageId.h>

namespace Web::HTML {

// Bounded, value-free wire representation of one source document's structural
// form roster. It is not a persistence or restore authorization format.
struct WEBCOMMON_API FormStructureObservation {
    enum class Status : u8 {
        Complete,
        Unsupported,
        DocumentMismatch,
        LimitExceeded,
    };

    enum class UnsupportedReason : u8 {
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

    enum class Kind : u8 {
        TextValue,
        Checkedness,
        SelectSelection,
    };

    struct FrameIdentity {
        PageId page_id;
        CrossProcessId navigable_id;
        CrossProcessId document_id;
        SessionHistoryEntryIdentity history_entry_identity;
        URL::URL document_url;
        URL::Origin document_origin { URL::Origin::create_opaque() };
        u32 traversal_ordinal { 0 };

        bool operator==(FrameIdentity const&) const = default;
    };

    struct Option {
        Vector<u32> child_node_path {};
        Optional<Utf16String> id_attribute {};
        Optional<Utf16String> value_attribute {};
        Optional<Utf16String> label_attribute {};

        bool operator==(Option const&) const = default;
    };

    struct Control {
        size_t tree_order_index { 0 };
        Kind kind { Kind::TextValue };
        Vector<u32> child_node_path {};
        Optional<Utf16FlyString> namespace_uri {};
        Utf16FlyString local_name {};
        Optional<Utf16String> id_attribute {};
        Optional<Utf16String> name_attribute {};
        Optional<Utf16FlyString> input_type {};
        Optional<size_t> radio_group_first_member_tree_order_index {};
        u32 radio_group_member_count { 0 };
        bool multiple_attribute { false };
        Vector<Option> options {};

        bool operator==(Control const&) const = default;
    };

    struct Frame {
        FrameIdentity identity;
        Status status { Status::Complete };
        UnsupportedReason unsupported_reason { UnsupportedReason::None };
        size_t visited_node_count { 0 };
        Vector<Control> controls {};

        bool operator==(Frame const&) const = default;
    };

    struct PageReply {
        u64 session_scope_id { 0 };
        i64 session_tab_id { 0 };
        u64 host_generation { 0 };
        u64 operation_nonce { 0 };
        PageId source_page_id;
        Vector<Frame> frames {};
    };

    // Browser-proposed work partition. The identities and budgets are claims until
    // a future IPC adapter authenticates the sender and derives them from live state.
    struct FrameRequest {
        FrameIdentity identity;
        size_t max_visited_node_count { 0 };

        bool operator==(FrameRequest const&) const = default;
    };

    struct PageRequest {
        PageId page_id;
        Vector<FrameRequest> frames {};

        bool operator==(PageRequest const&) const = default;
    };

    struct CaptureRequest {
        u64 session_scope_id { 0 };
        i64 session_tab_id { 0 };
        u64 host_generation { 0 };
        u64 operation_nonce { 0 };
        size_t total_visited_node_budget { 0 };
        Vector<PageRequest> pages {};

        bool operator==(CaptureRequest const&) const = default;
    };

    // A page-local, browser-issued request for value-free form activity facts.
    // The scope ID is an opaque nonce, not a session pointer or authentication token.
    struct ActivityPageRequest {
        i64 session_window_id { 0 };
        u64 session_scope_id { 0 };
        i64 session_tab_id { 0 };
        u64 host_generation { 0 };
        u64 operation_nonce { 0 };
        PageId source_page_id;
        size_t total_visited_node_budget { 0 };
        Vector<FrameRequest> frames {};

        bool operator==(ActivityPageRequest const&) const = default;
    };

    struct ActivityFrameResult {
        FrameIdentity identity;
        Status status { Status::DocumentMismatch };
        UnsupportedReason unsupported_reason { UnsupportedReason::None };
        bool has_dirty_fields { false };

        bool operator==(ActivityFrameResult const&) const = default;
    };

    struct ActivityPageReply {
        i64 session_window_id { 0 };
        u64 session_scope_id { 0 };
        i64 session_tab_id { 0 };
        u64 host_generation { 0 };
        u64 operation_nonce { 0 };
        PageId source_page_id;
        Vector<ActivityFrameResult> frames {};

        bool operator==(ActivityPageReply const&) const = default;
    };

    // One-page, value-free structural roster transport. This is deliberately
    // separate from the activity DTO and carries the shared lossless witness
    // type, including optional autocomplete and attribute-presence metadata.
    struct StructuralPageRequest {
        i64 session_window_id { 0 };
        u64 session_scope_id { 0 };
        i64 session_tab_id { 0 };
        u64 host_generation { 0 };
        u64 operation_nonce { 0 };
        PageId source_page_id;
        size_t total_visited_node_budget { 0 };
        Vector<FrameRequest> frames {};

        bool operator==(StructuralPageRequest const&) const = default;
    };

    struct StructuralFrame {
        FrameIdentity identity;
        Status status { Status::DocumentMismatch };
        UnsupportedReason unsupported_reason { UnsupportedReason::None };
        size_t visited_node_count { 0 };
        Vector<FormControlWitness> controls {};

        bool operator==(StructuralFrame const&) const = default;
    };

    struct StructuralPageReply {
        i64 session_window_id { 0 };
        u64 session_scope_id { 0 };
        i64 session_tab_id { 0 };
        u64 host_generation { 0 };
        u64 operation_nonce { 0 };
        PageId source_page_id;
        Vector<StructuralFrame> frames {};

        bool operator==(StructuralPageReply const&) const = default;
    };

    enum class StateDisposition : u8 {
        DefaultState,
        SavedField,
    };

    struct CapturedFieldState {
        Optional<Utf16String> value {};
        bool checked { false };
        bool indeterminate { false };
        Vector<u32> selected_option_indexes {};

        bool operator==(CapturedFieldState const&) const = default;
    };

    struct CapturedControl {
        FormControlWitness witness;
        StateDisposition disposition { StateDisposition::DefaultState };
        Optional<CapturedFieldState> state {};

        bool operator==(CapturedControl const&) const = default;
    };

    struct CapturedFrame {
        FrameIdentity identity;
        Status status { Status::DocumentMismatch };
        UnsupportedReason unsupported_reason { UnsupportedReason::None };
        size_t visited_node_count { 0 };
        Vector<CapturedControl> controls {};

        bool operator==(CapturedFrame const&) const = default;
    };

    struct FormStatePageReply {
        i64 session_window_id { 0 };
        u64 session_scope_id { 0 };
        i64 session_tab_id { 0 };
        u64 host_generation { 0 };
        u64 operation_nonce { 0 };
        PageId source_page_id;
        Vector<CapturedFrame> frames {};

        bool operator==(FormStatePageReply const&) const = default;
    };

    struct ActivityExpectedPage {
        PageId page_id;
        Vector<FrameRequest> frames {};
    };

    struct ActivityOperation {
        i64 session_window_id { 0 };
        u64 session_scope_id { 0 };
        i64 session_tab_id { 0 };
        u64 host_generation { 0 };
        u64 operation_nonce { 0 };
        size_t total_visited_node_budget { 0 };
    };

    struct ActivityAggregate {
        enum class Status : u8 {
            CompleteClean,
            CompleteDirty,
            Protected,
        };
        Status status { Status::Protected };
        Vector<ActivityFrameResult> frames {};
    };

    struct Limits {
        size_t max_frames { 4096 };
        size_t max_controls_per_frame { 4096 };
        size_t max_total_controls { 16'384 };
        size_t max_saved_fields { 4'096 };
        size_t max_total_options { 100'000 };
        size_t max_visited_nodes_per_frame { 100'000 };
        // Bounds aggregate traversal work across every frame in one capture operation.
        size_t max_total_visited_nodes { 1'000'000 };
        size_t max_options_per_select { 10'000 };
        size_t max_path_depth { 256 };
        size_t max_total_path_components { 1'000'000 };
        size_t max_total_string_code_units { 1'048'576 };
        size_t max_value_code_units { 1'048'576 };
        size_t max_total_value_code_units { 1'048'576 };
        size_t max_url_bytes { 16 * 1024 };
        size_t max_origin_bytes { 16 * 1024 };
        size_t max_wire_bytes { 8 * 1024 * 1024 };
    };

    static ErrorOr<void> validate_frame(Frame const&, Limits);
    static ErrorOr<void> validate_page_reply(PageReply const&, Limits);
    static ErrorOr<void> validate_capture_request(CaptureRequest const&, Limits);
    static ErrorOr<void> validate_activity_page_request(ActivityPageRequest const&, Limits);
    static ErrorOr<void> validate_activity_page_reply(ActivityPageReply const&, Limits);
    static ErrorOr<void> validate_structural_page_request(StructuralPageRequest const&, Limits);
    static ErrorOr<void> validate_structural_page_reply(StructuralPageReply const&, Limits);
    static ErrorOr<void> validate_form_state_page_reply(FormStatePageReply const&, Limits);

    // True only when every observed control has its unchanged default state.
    // Callers must still validate the containing frame status, identity and limits.
    static bool all_controls_are_default_state(Vector<CapturedControl> const&);

    // Shared sensitive-autocomplete token policy used by the DOM observer and
    // browser-side structural validators. Matching is ASCII-case-insensitive.
    static bool has_sensitive_autocomplete_token(Utf16View);
};

class WEBCOMMON_API FormStructureObservationCollector {
public:
    struct Operation {
        u64 session_scope_id { 0 };
        i64 session_tab_id { 0 };
        u64 host_generation { 0 };
        u64 operation_nonce { 0 };
    };

    struct ExpectedParticipant {
        FormStructureObservation::FrameIdentity identity;
    };

    static ErrorOr<FormStructureObservationCollector> create(Operation, Vector<ExpectedParticipant>, FormStructureObservation::Limits = {});

    // This checks correlation and exact partitions only. The caller must separately
    // authenticate the originating WebContentPage object before passing this reply.
    ErrorOr<void> accept_page_reply(FormStructureObservation::PageReply);

    // Returns frames in global canonical preorder only after every expected page replies
    // and the caller supplies the still-current canonical inventory.
    ErrorOr<Vector<FormStructureObservation::Frame>> finish(Vector<ExpectedParticipant> const& current_inventory);
    void cancel();
    bool is_terminal() const { return m_terminal; }

private:
    FormStructureObservationCollector(Operation operation, Vector<ExpectedParticipant> expected, FormStructureObservation::Limits limits)
        : m_operation(operation)
        , m_expected(move(expected))
        , m_limits(limits)
    {
    }

    void fail();

    Operation m_operation;
    Vector<ExpectedParticipant> m_expected;
    Vector<FormStructureObservation::PageReply> m_replies;
    FormStructureObservation::Limits m_limits;
    bool m_terminal { false };
};

// Aggregates activity results only after every expected page has replied and
// the browser supplies the still-current full canonical frame inventory. The
// caller remains responsible for authenticating the actual WebContentPage.
class WEBCOMMON_API FormActivityObservationCollector {
public:
    static ErrorOr<FormActivityObservationCollector> create(FormStructureObservation::ActivityOperation, Vector<FormStructureObservation::ActivityExpectedPage>, FormStructureObservation::Limits = {});
    ErrorOr<void> accept_page_reply(FormStructureObservation::ActivityPageReply);
    ErrorOr<FormStructureObservation::ActivityAggregate> finish(Vector<FormStructureObservation::FrameIdentity> const& current_inventory);
    void cancel();
    bool is_terminal() const { return m_terminal; }

private:
    struct ExpectedPage {
        FormStructureObservation::ActivityExpectedPage page;
        bool replied { false };
    };

    FormActivityObservationCollector(FormStructureObservation::ActivityOperation operation, FormStructureObservation::Limits limits)
        : m_operation(operation)
        , m_limits(limits)
    {
    }
    void fail();

    FormStructureObservation::ActivityOperation m_operation;
    Vector<ExpectedPage> m_pages;
    Vector<FormStructureObservation::FrameIdentity> m_expected_inventory;
    Vector<FormStructureObservation::ActivityFrameResult> m_results;
    FormStructureObservation::Limits m_limits;
    bool m_terminal { false };
};

}

namespace IPC {

template<>
WEBCOMMON_API ErrorOr<void> encode(Encoder&, Web::HTML::FormStructureObservation::PageReply const&);
template<>
WEBCOMMON_API ErrorOr<Web::HTML::FormStructureObservation::PageReply> decode(Decoder&);
template<>
WEBCOMMON_API ErrorOr<void> encode(Encoder&, Web::HTML::FormStructureObservation::CaptureRequest const&);
template<>
WEBCOMMON_API ErrorOr<Web::HTML::FormStructureObservation::CaptureRequest> decode(Decoder&);
template<>
WEBCOMMON_API ErrorOr<void> encode(Encoder&, Web::HTML::FormStructureObservation::ActivityPageRequest const&);
template<>
WEBCOMMON_API ErrorOr<Web::HTML::FormStructureObservation::ActivityPageRequest> decode(Decoder&);
template<>
WEBCOMMON_API ErrorOr<void> encode(Encoder&, Web::HTML::FormStructureObservation::ActivityPageReply const&);
template<>
WEBCOMMON_API ErrorOr<Web::HTML::FormStructureObservation::ActivityPageReply> decode(Decoder&);
template<>
WEBCOMMON_API ErrorOr<void> encode(Encoder&, Web::HTML::FormStructureObservation::StructuralPageRequest const&);
template<>
WEBCOMMON_API ErrorOr<Web::HTML::FormStructureObservation::StructuralPageRequest> decode(Decoder&);
template<>
WEBCOMMON_API ErrorOr<void> encode(Encoder&, Web::HTML::FormStructureObservation::StructuralPageReply const&);
template<>
WEBCOMMON_API ErrorOr<Web::HTML::FormStructureObservation::StructuralPageReply> decode(Decoder&);
template<>
WEBCOMMON_API ErrorOr<void> encode(Encoder&, Web::HTML::FormStructureObservation::FormStatePageReply const&);
template<>
WEBCOMMON_API ErrorOr<Web::HTML::FormStructureObservation::FormStatePageReply> decode(Decoder&);

}
