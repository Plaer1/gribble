/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Optional.h>
#include <LibWebCommon/HTML/FormStructureObservation.h>
#include <LibWebView/SessionStore.h>
#include <LibWebView/TabModel.h>

namespace WebView {

class BrowsingSession;

}

namespace Ladybird {

// A read-only inventory of browser-owned facts. This deliberately cannot
// produce a hibernation-policy input or authorize a page to be disposed.
class TabHibernationFacts {
public:
    enum class State : u8 {
        Unknown,
        Inactive,
        Active,
        Unsupported,
    };

    struct Observation {
        WebView::SessionTabId tab_id { 0 };
        Optional<WebView::TabLifecycle> lifecycle;
        Optional<u64> generation;
        State pinned { State::Unknown };
        State selected_in_any_window { State::Unknown };
        State active_in_any_window { State::Unknown };
        State visible_in_any_window { State::Unknown };
        State loading { State::Unknown };
        State audible { State::Unknown };
        State beforeunload_or_modal { State::Unknown };
        State keep_awake_tab { State::Unknown };
        State keep_awake_stack { State::Unknown };
        State keep_awake_site { State::Unknown };
        State devtools { State::Unknown };
        State capture_or_call { State::Unknown };
        State picture_in_picture { State::Unknown };
        State downloads_or_uploads { State::Unknown };
        State dirty_edits { State::Unknown };
        State participant_inventory { State::Unknown };

        bool contains_unknowns() const;
        bool may_dispose_page() const { return false; }
    };

    static Observation observe(WebView::BrowsingSession const&, WebView::SessionTabId);
    static State form_activity_state(Optional<Web::HTML::FormStructureObservation::ActivityAggregate> const&);
    static void update_form_activity(Observation&, Optional<Web::HTML::FormStructureObservation::ActivityAggregate> const&);
};

}
