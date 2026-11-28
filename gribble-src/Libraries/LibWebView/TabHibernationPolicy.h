/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Optional.h>
#include <LibWebView/Export.h>
#include <LibWebView/SessionHistory.h>
#include <LibWebView/TabModel.h>

namespace WebView {

class WEBVIEW_API TabHibernationPolicy {
public:
    enum class Reason : u8 {
        Eligible,
        AlreadyInactive,
        IncompleteSignals,
        Active,
        Audible,
        Capturing,
        PictureInPicture,
        Download,
        BeforeUnload,
        DirtyForm,
        KeepAwake,
        TransitionPending,
        InvalidSnapshot,
        PostResource,
        UnsupportedURL,
        HistoryLimits,
        Pinned,
        DevTools,
        Dialog,
        Loading,
        Unrecoverable,
        CaptureUnavailable,
    };

    static StringView reason_description(Reason);

    struct Input {
        TabLifecycle lifecycle { TabLifecycle::Dormant };
        u64 host_generation { 0 };
        Optional<u64> activity_generation {};
        Optional<u64> capture_generation {};
        bool active { false };
        bool audible { false };
        bool capturing { false };
        bool picture_in_picture { false };
        bool downloads { false };
        bool beforeunload { false };
        bool dirty_form { false };
        bool keep_awake_tab { false };
        bool keep_awake_stack { false };
        bool keep_awake_site { false };
        bool transition_pending { false };
        bool activity_signals_complete { false };
        bool history_state_captured { false };
        bool form_state_captured { false };
        bool scroll_state_captured { false };
        bool session_storage_preserved { false };
        bool manual_request { false };
        // Automatic requests also protect pinned pages; a manual request names its target explicitly.
        bool pinned { false };
        bool devtools { false };
        bool dialog { false };
        bool loading { false };
        // A page whose history the session store cannot hold would lose its state on wake.
        bool unrecoverable { false };
        SessionHistorySnapshot const* snapshot { nullptr };
    };

    struct Result {
        Reason reason { Reason::IncompleteSignals };
        bool eligible() const { return reason == Reason::Eligible; }
    };

    // Checks whether a request may attempt capture. This validates hard protections and
    // the currently browser-owned history, but it is not a disposal authorization.
    // The final evaluate() still requires fresh generation-matched capture evidence.
    static Result evaluate_request(Input const&);

    static Result evaluate(Input const&);

    // Validates a snapshot for the native history-only restore path. This does
    // not claim that form state, sessionStorage, or page runtime state is saved.
    static Result validate_snapshot_for_native_restore(SessionHistorySnapshot const&);
};

}
