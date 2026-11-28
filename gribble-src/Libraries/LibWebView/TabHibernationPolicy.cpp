/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibURL/InternalURLs.h>
#include <LibURL/Parser.h>
#include <LibWebView/TabHibernationPolicy.h>

namespace WebView {

static constexpr size_t maximum_history_entries = 100'000;
static constexpr size_t maximum_history_depth = 64;

static bool is_recognized_internal_webui_url(URL::URL const& url)
{
    if (url.scheme() != "about"sv)
        return false;
    auto page_url = url;
    page_url.set_fragment({});
    return URL::is_webui_url(page_url);
}

static TabHibernationPolicy::Reason inspect_snapshot(SessionHistorySnapshot const* snapshot, bool allow_registered_webui_urls = false)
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
                && serialized != "about:blank"sv
                && !(allow_registered_webui_urls && is_recognized_internal_webui_url(entry.url)))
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

static Optional<TabHibernationPolicy::Reason> hard_protection_reason(TabHibernationPolicy::Input const& input)
{
    using Reason = TabHibernationPolicy::Reason;
    if (input.lifecycle == TabLifecycle::Dormant || input.lifecycle == TabLifecycle::Hibernated)
        return Reason::AlreadyInactive;
    if (input.lifecycle != TabLifecycle::Live || input.transition_pending)
        return Reason::TransitionPending;
    if (input.active)
        return Reason::Active;
    if (input.audible)
        return Reason::Audible;
    if (input.capturing)
        return Reason::Capturing;
    if (input.picture_in_picture)
        return Reason::PictureInPicture;
    if (input.downloads)
        return Reason::Download;
    if (input.beforeunload)
        return Reason::BeforeUnload;
    if (input.dirty_form)
        return Reason::DirtyForm;
    if (input.keep_awake_tab || input.keep_awake_stack || input.keep_awake_site)
        return Reason::KeepAwake;
    if (input.devtools)
        return Reason::DevTools;
    if (input.dialog)
        return Reason::Dialog;
    if (input.loading)
        return Reason::Loading;
    if (input.pinned && !input.manual_request)
        return Reason::Pinned;
    if (input.unrecoverable)
        return Reason::Unrecoverable;
    return {};
}

TabHibernationPolicy::Result TabHibernationPolicy::evaluate_request(Input const& input)
{
    if (auto reason = hard_protection_reason(input); reason.has_value())
        return { reason.value() };
    return { inspect_snapshot(input.snapshot) };
}

TabHibernationPolicy::Result TabHibernationPolicy::evaluate(Input const& input)
{
    using Reason = TabHibernationPolicy::Reason;
    if (auto reason = hard_protection_reason(input); reason.has_value())
        return { reason.value() };
    if (!input.capture_generation.has_value() || input.capture_generation.value() != input.host_generation
        || !input.history_state_captured || !input.form_state_captured || !input.scroll_state_captured || !input.session_storage_preserved)
        return { Reason::CaptureUnavailable };
    if (!input.activity_signals_complete || !input.activity_generation.has_value() || input.activity_generation.value() != input.host_generation)
        return { Reason::IncompleteSignals };
    return { inspect_snapshot(input.snapshot) };
}

TabHibernationPolicy::Result TabHibernationPolicy::validate_snapshot_for_native_restore(SessionHistorySnapshot const& snapshot)
{
    return { inspect_snapshot(&snapshot, true) };
}

StringView TabHibernationPolicy::reason_description(Reason reason)
{
    switch (reason) {
    case Reason::Eligible:
        return "eligible"sv;
    case Reason::AlreadyInactive:
        return "already asleep"sv;
    case Reason::IncompleteSignals:
        return "activity unknown"sv;
    case Reason::Active:
        return "active tab"sv;
    case Reason::Audible:
        return "playing audio"sv;
    case Reason::Capturing:
        return "using camera or microphone"sv;
    case Reason::PictureInPicture:
        return "picture-in-picture"sv;
    case Reason::Download:
        return "download in progress"sv;
    case Reason::BeforeUnload:
        return "page asks before leaving"sv;
    case Reason::DirtyForm:
        return "unsaved form input"sv;
    case Reason::KeepAwake:
        return "kept awake"sv;
    case Reason::TransitionPending:
        return "busy"sv;
    case Reason::InvalidSnapshot:
        return "history cannot be restored"sv;
    case Reason::PostResource:
        return "page was submitted with a form"sv;
    case Reason::UnsupportedURL:
        return "internal or unsupported page"sv;
    case Reason::HistoryLimits:
        return "history too large"sv;
    case Reason::Pinned:
        return "pinned"sv;
    case Reason::DevTools:
        return "developer tools attached"sv;
    case Reason::Dialog:
        return "dialog open"sv;
    case Reason::Loading:
        return "still loading"sv;
    case Reason::Unrecoverable:
        return "not saved in the session"sv;
    case Reason::CaptureUnavailable:
        return "fresh page state capture unavailable"sv;
    }
    VERIFY_NOT_REACHED();
}

}
