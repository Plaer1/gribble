/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/Optional.h>
#include <AK/Utf16String.h>
#include <AK/Vector.h>
#include <LibURL/Origin.h>
#include <LibURL/URL.h>
#include <LibWebCommon/HTML/CrossProcessId.h>
#include <LibWebCommon/HTML/FormControlWitness.h>
#include <LibWebCommon/HTML/FormStructureObservation.h>
#include <LibWebCommon/HTML/SessionHistoryEntryIdentity.h>
#include <LibWebView/Export.h>

namespace WebView {

// In-memory contract only. This type intentionally has no IPC or persistence encoder.
struct TabFormRestoreSnapshot {
    static constexpr u32 current_version = 2;

    using ControlKind = Web::HTML::FormControlKind;

    enum class UnsupportedControl : u8 {
        Password,
        File,
        SensitiveAutocomplete,
        ContentEditable,
        FormAssociatedCustomElement,
        Unknown,
    };

    enum class StateDisposition : u8 {
        Unknown,
        DefaultState,
        SavedField,
    };

    struct FrameIdentity {
        Web::HTML::CrossProcessId navigable_id;
        Web::HTML::CrossProcessId document_id;
        Vector<u32> frame_path {};
        URL::URL document_url {};
        URL::Origin document_origin { URL::Origin::create_opaque() };

        bool operator==(FrameIdentity const&) const = default;
    };

    using ElementWitness = Web::HTML::FormElementWitness;
    using OptionWitness = Web::HTML::FormOptionWitness;
    using ControlWitness = Web::HTML::FormControlWitness;

    struct CapturedControlWitness {
        ControlWitness structure;
        StateDisposition state_disposition { StateDisposition::Unknown };
    };

    struct Field {
        size_t tree_order_index { 0 };
        ControlKind kind { ControlKind::TextInput };
        ElementWitness element;
        Utf16String value {};
        bool checked { false };
        bool indeterminate { false };
        Vector<OptionWitness> options {};
        Vector<u32> selected_option_indexes {};

        bool operator==(Field const&) const = default;
    };

    struct Frame {
        FrameIdentity identity;
        bool control_roster_complete { false };
        Vector<CapturedControlWitness> control_roster {};
        Vector<Field> fields {};
        Vector<UnsupportedControl> unsupported_controls {};
    };

    struct TargetFrame {
        FrameIdentity identity;
        bool control_roster_complete { false };
        Vector<ControlWitness> controls {};
        Vector<UnsupportedControl> unsupported_controls {};
    };

    struct TargetWitness {
        u32 version { current_version };
        bool complete { false };
        i64 session_tab_id { 0 };
        u64 destination_host_generation { 0 };
        u64 operation_nonce { 0 };
        Web::HTML::SessionHistoryEntryIdentity destination_history_entry_identity;
        Vector<TargetFrame> frames {};
    };

    struct Authority {
        i64 session_tab_id { 0 };
        u64 host_generation { 0 };
        u64 capture_nonce { 0 };
        Web::HTML::SessionHistoryEntryIdentity history_entry_identity;
        Vector<FrameIdentity> frames {};
    };

    struct Limits {
        size_t max_frames { 4096 };
        size_t max_controls_per_frame { 4096 };
        size_t max_controls { 16'384 };
        size_t max_fields { 4096 };
        size_t max_value_code_units { 1'048'576 };
        size_t max_total_value_code_units { 1'048'576 };
        size_t max_locator_depth { 256 };
        size_t max_total_locator_components { 1'000'000 };
        size_t max_options_per_select { 10'000 };
        size_t max_identity_string_bytes { 16 * 1024 };
        size_t max_total_identity_string_bytes { 4 * 1024 * 1024 };
    };

    u32 version { current_version };
    i64 session_tab_id { 0 };
    u64 host_generation { 0 };
    u64 capture_nonce { 0 };
    Web::HTML::SessionHistoryEntryIdentity history_entry_identity;
    Vector<Frame> frames {};

    WEBVIEW_API ErrorOr<void> validate(Authority const&) const;
    WEBVIEW_API ErrorOr<void> validate(Authority const&, Limits) const;
};

// Browser-side conversion context for the deliberately narrow root-document
// adapter. The caller must populate this from its live, owner-checked inventory.
struct RootFormSnapshotContext {
    i64 session_window_id { 0 };
    u64 session_scope_id { 0 };
    Web::PageId source_page_id;
    TabFormRestoreSnapshot::Authority authority;
    TabFormRestoreSnapshot::FrameIdentity root_frame;
    u32 root_traversal_ordinal { 0 };
};

WEBVIEW_API ErrorOr<TabFormRestoreSnapshot> adapt_root_form_state_reply(
    Web::HTML::FormStructureObservation::FormStatePageReply const&, RootFormSnapshotContext const&);

// Builds a target witness incrementally so producers can enforce caps before growing vectors.
class WEBVIEW_API TabFormRestoreTargetWitnessBuilder {
public:
    explicit TabFormRestoreTargetWitnessBuilder(TabFormRestoreSnapshot::Limits limits)
        : m_limits(limits)
    {
    }

    ErrorOr<void> set_destination_context(i64 session_tab_id, u64 host_generation, u64 operation_nonce, Web::HTML::SessionHistoryEntryIdentity);
    ErrorOr<size_t> append_frame(TabFormRestoreSnapshot::FrameIdentity);
    ErrorOr<void> append_control(size_t frame_index, TabFormRestoreSnapshot::ControlWitness);
    ErrorOr<void> append_unsupported_control(size_t frame_index, TabFormRestoreSnapshot::UnsupportedControl);
    ErrorOr<void> complete_frame(size_t frame_index);
    ErrorOr<TabFormRestoreSnapshot::TargetWitness> finish();

private:
    TabFormRestoreSnapshot::Limits m_limits;
    TabFormRestoreSnapshot::TargetWitness m_target;
    Vector<u8> m_frame_completion;
    size_t m_control_count { 0 };
    size_t m_locator_components { 0 };
    size_t m_identity_string_bytes { 0 };
    bool m_destination_context_set { false };
};

}
