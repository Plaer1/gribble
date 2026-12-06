/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <LibWebView/TabFormRestoreSnapshot.h>

namespace WebView {

// Browser-issued description of the destination document tree. The browser
// constructs this only after checking the current tab/host/history and complete
// canonical frame inventory. Callers must not treat the value object itself as
// authentication.
struct TabFormRestoreDestinationTicket {
    struct FrameMapping {
        size_t source_frame_index { 0 };
        TabFormRestoreSnapshot::FrameIdentity source_identity;
        TabFormRestoreSnapshot::FrameIdentity destination_identity;
    };

    i64 session_tab_id { 0 };
    u64 source_host_generation { 0 };
    u64 source_capture_nonce { 0 };
    Web::HTML::SessionHistoryEntryIdentity source_history_entry_identity;
    u64 destination_host_generation { 0 };
    u64 operation_nonce { 0 };
    Web::HTML::SessionHistoryEntryIdentity destination_history_entry_identity;
    Vector<FrameMapping> frame_mappings {};
};

// Pure structural comparison only. A caller must supply a complete, trusted
// renderer witness and browser-issued destination ticket. This does not apply
// values or establish that the caller is authorized to create the ticket.
class WEBVIEW_API TabFormRestoreTargetMatcher {
public:
    static ErrorOr<void> validate(TabFormRestoreSnapshot const&, TabFormRestoreSnapshot::TargetWitness const&, TabFormRestoreSnapshot::Authority const& capture_authority, TabFormRestoreDestinationTicket const&);
    static ErrorOr<void> validate(TabFormRestoreSnapshot const&, TabFormRestoreSnapshot::TargetWitness const&, TabFormRestoreSnapshot::Authority const& capture_authority, TabFormRestoreDestinationTicket const&, TabFormRestoreSnapshot::Limits);
};

}
