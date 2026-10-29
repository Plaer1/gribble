/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibURL/Parser.h>
#include <LibWebView/TabHibernationPolicy.h>

namespace WebView {

static constexpr size_t maximum_history_entries = 100'000;
static constexpr size_t maximum_history_depth = 64;

static TabHibernationPolicy::Reason inspect_snapshot(SessionHistorySnapshot const* snapshot)
{
    if (!snapshot)
        return TabHibernationPolicy::Reason::InvalidSnapshot;

    struct EntryList {
        Vector<Web::HTML::SessionHistoryEntryDescriptor> const* entries;
        size_t depth;
    };
    Vector<EntryList> pending;
    pending.append({ &snapshot->entries, 1 });
    size_t visited_entries = 0;
    size_t visited_lists = 1;

    while (!pending.is_empty()) {
        auto current = pending.take_last();
        if (current.depth > maximum_history_depth)
            return TabHibernationPolicy::Reason::HistoryLimits;
        for (auto const& entry : *current.entries) {
            if (++visited_entries > maximum_history_entries)
                return TabHibernationPolicy::Reason::HistoryLimits;
            auto serialized = entry.url.serialize();
            if (serialized.is_empty() || !URL::Parser::basic_parse(serialized.bytes_as_string_view()).has_value())
                return TabHibernationPolicy::Reason::InvalidSnapshot;
            auto scheme = entry.url.scheme();
            if (scheme != "http"sv && scheme != "https"sv && scheme != "file"sv
                && serialized != "about:blank"sv)
                return TabHibernationPolicy::Reason::UnsupportedURL;
            if (entry.document_state.resource.has<Web::HTML::POSTResource>())
                return TabHibernationPolicy::Reason::PostResource;
            if (!entry.document_state.nested_histories.is_empty()) {
                if (current.depth >= maximum_history_depth)
                    return TabHibernationPolicy::Reason::HistoryLimits;
                for (auto const& nested : entry.document_state.nested_histories) {
                    if (++visited_lists > maximum_history_entries)
                        return TabHibernationPolicy::Reason::HistoryLimits;
                    pending.append({ &nested.entries, current.depth + 1 });
                }
            }
        }
    }

    if (validate_snapshot_is_restorable(snapshot->entries, snapshot->used_steps, snapshot->current_used_step_index).is_error())
        return TabHibernationPolicy::Reason::InvalidSnapshot;
    return TabHibernationPolicy::Reason::Eligible;
}

TabHibernationPolicy::Result TabHibernationPolicy::evaluate(Input const& input)
{
    if (input.lifecycle == TabLifecycle::Dormant || input.lifecycle == TabLifecycle::Hibernated)
        return { Reason::AlreadyInactive };
    if (input.lifecycle != TabLifecycle::Live || input.transition_pending)
        return { Reason::TransitionPending };
    if (!input.activity_signals_complete)
        return { Reason::IncompleteSignals };
    if (input.active)
        return { Reason::Active };
    if (input.audible)
        return { Reason::Audible };
    if (input.capturing)
        return { Reason::Capturing };
    if (input.picture_in_picture)
        return { Reason::PictureInPicture };
    if (input.downloads)
        return { Reason::Download };
    if (input.beforeunload)
        return { Reason::BeforeUnload };
    if (input.dirty_form)
        return { Reason::DirtyForm };
    if (input.keep_awake_tab || input.keep_awake_stack || input.keep_awake_site)
        return { Reason::KeepAwake };
    return { inspect_snapshot(input.snapshot) };
}

}
