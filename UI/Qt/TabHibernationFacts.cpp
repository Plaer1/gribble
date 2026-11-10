/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <UI/Qt/TabHibernationFacts.h>

#include <AK/Assertions.h>
#include <LibAudio/Audibility.h>
#include <LibWebView/BrowsingSession.h>
#include <UI/Qt/BrowserWindow.h>
#include <UI/Qt/Tab.h>

#include <QApplication>

namespace Ladybird {

static TabHibernationFacts::State state_from_bool(bool value)
{
    return value ? TabHibernationFacts::State::Active : TabHibernationFacts::State::Inactive;
}

bool TabHibernationFacts::Observation::contains_unknowns() const
{
    return pinned == State::Unknown
        || selected_in_any_window == State::Unknown
        || active_in_any_window == State::Unknown
        || visible_in_any_window == State::Unknown
        || loading == State::Unknown
        || audible == State::Unknown
        || beforeunload_or_modal == State::Unknown
        || keep_awake_tab == State::Unknown
        || keep_awake_stack == State::Unknown
        || keep_awake_site == State::Unknown
        || devtools == State::Unknown
        || capture_or_call == State::Unknown
        || picture_in_picture == State::Unknown
        || downloads_or_uploads == State::Unknown
        || dirty_edits == State::Unknown
        || participant_inventory == State::Unknown;
}

TabHibernationFacts::Observation TabHibernationFacts::observe(WebView::BrowsingSession const& session, WebView::SessionTabId id)
{
    Observation result;
    result.tab_id = id;
    auto const& model = session.tab_model();
    auto const* record = model.tab(id);
    if (!record)
        return result;

    result.lifecycle = record->lifecycle;
    result.generation = record->generation;
    result.pinned = state_from_bool(record->pinned);
    result.keep_awake_tab = state_from_bool(record->keep_awake);

    bool ancestor_keep_awake = false;
    bool ancestors_complete = true;
    auto parent = record->parent_stack;
    while (parent.has_value()) {
        auto const* stack = model.stack(parent.value());
        if (!stack) {
            ancestors_complete = false;
            break;
        }
        ancestor_keep_awake |= stack->keep_awake;
        parent = stack->parent_stack;
    }
    if (ancestors_complete)
        result.keep_awake_stack = state_from_bool(ancestor_keep_awake);

    result.keep_awake_site = State::Unknown;
    result.devtools = State::Unknown;
    result.capture_or_call = State::Unknown;
    result.picture_in_picture = State::Unknown;
    result.downloads_or_uploads = State::Unknown;
    result.dirty_edits = State::Unknown;
    result.participant_inventory = State::Unknown;

    bool active = false;
    bool selected = false;
    bool visible = false;
    bool saw_matching_window = false;
    bool found_host = false;
    bool duplicate_host = false;
    bool window_inventory_complete = true;

    for (auto* widget : QApplication::topLevelWidgets()) {
        auto* window = qobject_cast<BrowserWindow*>(widget);
        if (!window || &window->session().tab_model() != &model)
            continue;

        saw_matching_window = true;
        auto window_id = window->session_window_id();
        if (!window_id.has_value()) {
            window_inventory_complete = false;
            continue;
        }

        active |= model.active_tab(window_id.value()) == id;
        selected |= model.selected_tab(window_id.value()) == id;
        for (int index = 0; index < window->tab_count(); ++index) {
            auto* tab = window->tab_at(index);
            if (!tab || tab->logical_tab_id() != id)
                continue;
            if (found_host) {
                duplicate_host = true;
                continue;
            }
            found_host = true;
            visible |= tab->isVisible();
            result.loading = state_from_bool(tab->is_loading());
            result.audible = state_from_bool(tab->view().audibility() == Audio::Audibility::Audible);
            result.beforeunload_or_modal = state_from_bool(tab->view().needs_beforeunload_check());
        }
    }

    if (window_inventory_complete && saw_matching_window) {
        result.active_in_any_window = state_from_bool(active);
        result.selected_in_any_window = state_from_bool(selected);
    }
    if (window_inventory_complete && found_host && !duplicate_host)
        result.visible_in_any_window = state_from_bool(visible);

    // A Live model row without exactly one matching Qt host is inconsistent;
    // retain Unknown runtime facts instead of treating the host as inactive.
    if (record->lifecycle == WebView::TabLifecycle::Live && (!found_host || duplicate_host)) {
        result.loading = State::Unknown;
        result.audible = State::Unknown;
        result.beforeunload_or_modal = State::Unknown;
        result.visible_in_any_window = State::Unknown;
    }

    return result;
}

TabHibernationFacts::State TabHibernationFacts::form_activity_state(Optional<Web::HTML::FormStructureObservation::ActivityAggregate> const& aggregate)
{
    if (!aggregate.has_value())
        return State::Unknown;

    switch (aggregate->status) {
    case Web::HTML::FormStructureObservation::ActivityAggregate::Status::CompleteClean:
        return State::Inactive;
    case Web::HTML::FormStructureObservation::ActivityAggregate::Status::CompleteDirty:
        return State::Active;
    case Web::HTML::FormStructureObservation::ActivityAggregate::Status::Protected:
        return State::Unsupported;
    }
    return State::Unknown;
}

void TabHibernationFacts::update_form_activity(Observation& observation, Optional<Web::HTML::FormStructureObservation::ActivityAggregate> const& aggregate)
{
    // This is presentation data only. It deliberately does not change lifecycle,
    // readiness, or the result of may_dispose_page().
    observation.dirty_edits = form_activity_state(aggregate);
}

}
