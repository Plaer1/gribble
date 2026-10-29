/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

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
    };

    struct Input {
        TabLifecycle lifecycle { TabLifecycle::Dormant };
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
        bool manual_request { false };
        SessionHistorySnapshot const* snapshot { nullptr };
    };

    struct Result {
        Reason reason { Reason::IncompleteSignals };
        bool eligible() const { return reason == Reason::Eligible; }
    };

    static Result evaluate(Input const&);
};

}
