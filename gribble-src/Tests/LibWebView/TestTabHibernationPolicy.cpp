/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <LibWebView/TabHibernationPolicy.h>

using namespace WebView;

static URL::URL policy_url(StringView value)
{
    auto parsed = URL::Parser::basic_parse(value);
    VERIFY(parsed.has_value());
    return parsed.release_value();
}

static SessionHistorySnapshot safe_snapshot()
{
    SessionHistorySnapshot snapshot;
    Web::HTML::SessionHistoryEntryDescriptor entry;
    entry.step = 0;
    entry.url = policy_url("https://eligible.example/"sv);
    entry.document_state.id = { 1, 1 };
    entry.document_state.ever_populated = true;
    entry.document_state.history_policy_container = Web::HTML::DocumentStateClient::Tag;
    snapshot.entries.append(move(entry));
    snapshot.used_steps.append(0);
    snapshot.current_used_step_index = 0;
    return snapshot;
}

static TabHibernationPolicy::Input eligible_input(SessionHistorySnapshot const& snapshot)
{
    return {
        .lifecycle = TabLifecycle::Live,
        .host_generation = 7,
        .activity_generation = 7,
        .capture_generation = 7,
        .activity_signals_complete = true,
        .history_state_captured = true,
        .form_state_captured = true,
        .scroll_state_captured = true,
        .session_storage_preserved = true,
        .snapshot = &snapshot,
    };
}

TEST_CASE(known_background_get_history_is_eligible)
{
    auto snapshot = safe_snapshot();
    EXPECT_EQ(TabHibernationPolicy::evaluate(eligible_input(snapshot)).reason, TabHibernationPolicy::Reason::Eligible);
}

TEST_CASE(unknown_or_protected_live_state_is_never_eligible)
{
    auto snapshot = safe_snapshot();
    auto input = eligible_input(snapshot);
    input.activity_signals_complete = false;
    EXPECT_EQ(TabHibernationPolicy::evaluate(input).reason, TabHibernationPolicy::Reason::IncompleteSignals);

    input.activity_signals_complete = true;
    input.dirty_form = true;
    EXPECT_EQ(TabHibernationPolicy::evaluate(input).reason, TabHibernationPolicy::Reason::DirtyForm);
    input.dirty_form = false;
    input.audible = true;
    EXPECT_EQ(TabHibernationPolicy::evaluate(input).reason, TabHibernationPolicy::Reason::Audible);
    input.audible = false;
    input.keep_awake_stack = true;
    EXPECT_EQ(TabHibernationPolicy::evaluate(input).reason, TabHibernationPolicy::Reason::KeepAwake);
    input.keep_awake_stack = false;
    input.manual_request = true;
    input.active = true;
    EXPECT_EQ(TabHibernationPolicy::evaluate(input).reason, TabHibernationPolicy::Reason::Active);
}

TEST_CASE(live_disposal_requires_generation_matched_activity_and_complete_state_capture)
{
    auto snapshot = safe_snapshot();
    auto input = eligible_input(snapshot);
    input.manual_request = true;

    input.activity_signals_complete = false;
    EXPECT_EQ(TabHibernationPolicy::evaluate(input).reason, TabHibernationPolicy::Reason::IncompleteSignals);
    input.activity_signals_complete = true;
    input.activity_generation = 6;
    EXPECT_EQ(TabHibernationPolicy::evaluate(input).reason, TabHibernationPolicy::Reason::IncompleteSignals);
    input.activity_generation = input.host_generation;

    input.capture_generation = 6;
    EXPECT_EQ(TabHibernationPolicy::evaluate(input).reason, TabHibernationPolicy::Reason::CaptureUnavailable);
    input.capture_generation = input.host_generation;
    input.history_state_captured = false;
    EXPECT_EQ(TabHibernationPolicy::evaluate(input).reason, TabHibernationPolicy::Reason::CaptureUnavailable);
    input.history_state_captured = true;
    input.form_state_captured = false;
    EXPECT_EQ(TabHibernationPolicy::evaluate(input).reason, TabHibernationPolicy::Reason::CaptureUnavailable);
    input.form_state_captured = true;
    input.scroll_state_captured = false;
    EXPECT_EQ(TabHibernationPolicy::evaluate(input).reason, TabHibernationPolicy::Reason::CaptureUnavailable);
    input.scroll_state_captured = true;
    input.session_storage_preserved = false;
    EXPECT_EQ(TabHibernationPolicy::evaluate(input).reason, TabHibernationPolicy::Reason::CaptureUnavailable);

    // Only a synthetic complete report for the same host generation can pass this policy gate.
    input.session_storage_preserved = true;
    EXPECT_EQ(TabHibernationPolicy::evaluate(input).reason, TabHibernationPolicy::Reason::Eligible);
}

TEST_CASE(live_hibernation_defaults_to_unavailable_without_capture_evidence)
{
    TabHibernationPolicy::Input input;
    input.lifecycle = TabLifecycle::Live;
    EXPECT_EQ(TabHibernationPolicy::evaluate(input).reason, TabHibernationPolicy::Reason::CaptureUnavailable);
}

TEST_CASE(request_preflight_checks_protections_and_history_without_claiming_capture)
{
    auto snapshot = safe_snapshot();
    TabHibernationPolicy::Input input;
    input.lifecycle = TabLifecycle::Live;
    input.host_generation = 7;
    input.snapshot = &snapshot;

    EXPECT_EQ(TabHibernationPolicy::evaluate_request(input).reason, TabHibernationPolicy::Reason::Eligible);
    EXPECT_EQ(TabHibernationPolicy::evaluate(input).reason, TabHibernationPolicy::Reason::CaptureUnavailable);

    input.dirty_form = true;
    EXPECT_EQ(TabHibernationPolicy::evaluate_request(input).reason, TabHibernationPolicy::Reason::DirtyForm);
    input.dirty_form = false;

    input.snapshot = nullptr;
    EXPECT_EQ(TabHibernationPolicy::evaluate_request(input).reason, TabHibernationPolicy::Reason::InvalidSnapshot);
}

TEST_CASE(inactive_tabs_need_no_snapshot_and_dormant_batch_does_not_activate)
{
    for (size_t i = 0; i < 3000; ++i) {
        TabHibernationPolicy::Input input;
        input.lifecycle = TabLifecycle::Dormant;
        EXPECT_EQ(TabHibernationPolicy::evaluate(input).reason, TabHibernationPolicy::Reason::AlreadyInactive);
    }
    TabHibernationPolicy::Input hibernated;
    hibernated.lifecycle = TabLifecycle::Hibernated;
    EXPECT_EQ(TabHibernationPolicy::evaluate(hibernated).reason, TabHibernationPolicy::Reason::AlreadyInactive);
}

TEST_CASE(post_nested_history_and_unsupported_url_are_rejected)
{
    auto snapshot = safe_snapshot();
    Web::HTML::SessionHistoryEntryDescriptor parent;
    parent.step = 0;
    parent.url = policy_url("https://eligible.example/"sv);
    parent.document_state.id = { 1, 1 };
    parent.document_state.ever_populated = true;
    parent.document_state.history_policy_container = Web::HTML::DocumentStateClient::Tag;
    auto nested = safe_snapshot().entries.take_first();
    nested.document_state.resource = Web::HTML::POSTResource {};
    Web::HTML::SessionHistoryNestedHistoryDescriptor nested_history;
    nested_history.id = { 2, 1 };
    nested_history.entries.append(move(nested));
    parent.document_state.nested_histories.append(move(nested_history));
    snapshot.entries.clear();
    snapshot.entries.append(move(parent));
    EXPECT_EQ(TabHibernationPolicy::evaluate(eligible_input(snapshot)).reason, TabHibernationPolicy::Reason::PostResource);

    auto unsupported = safe_snapshot();
    unsupported.entries[0].url = policy_url("data:text/plain,hello"sv);
    EXPECT_EQ(TabHibernationPolicy::evaluate(eligible_input(unsupported)).reason, TabHibernationPolicy::Reason::UnsupportedURL);

    auto invalid = safe_snapshot();
    invalid.entries[0].url = {};
    EXPECT_EQ(TabHibernationPolicy::evaluate(eligible_input(invalid)).reason, TabHibernationPolicy::Reason::InvalidSnapshot);
}

TEST_CASE(excessive_history_depth_is_rejected_before_recursive_validation)
{
    auto snapshot = safe_snapshot();
    Web::HTML::SessionHistoryEntryDescriptor* current = &snapshot.entries[0];
    for (size_t depth = 0; depth < 66; ++depth) {
        Web::HTML::SessionHistoryNestedHistoryDescriptor nested;
        nested.id = { 2, depth + 1 };
        Web::HTML::SessionHistoryEntryDescriptor entry;
        entry.step = 0;
        entry.url = policy_url("https://eligible.example/"sv);
        entry.document_state.id = { 1, depth + 2 };
        entry.document_state.ever_populated = true;
        entry.document_state.history_policy_container = Web::HTML::DocumentStateClient::Tag;
        nested.entries.append(move(entry));
        current->document_state.nested_histories.append(move(nested));
        current = &current->document_state.nested_histories.last().entries[0];
    }
    EXPECT_EQ(TabHibernationPolicy::evaluate(eligible_input(snapshot)).reason, TabHibernationPolicy::Reason::HistoryLimits);
}

TEST_CASE(runtime_protections_cover_pins_devtools_dialogs_loading_and_unrecoverable_pages)
{
    auto snapshot = safe_snapshot();
    auto input = eligible_input(snapshot);

    input.pinned = true;
    EXPECT_EQ(TabHibernationPolicy::evaluate(input).reason, TabHibernationPolicy::Reason::Pinned);
    // A manual request names its target, so pinning alone does not protect it; hard protections still apply.
    input.manual_request = true;
    EXPECT_EQ(TabHibernationPolicy::evaluate(input).reason, TabHibernationPolicy::Reason::Eligible);
    input.audible = true;
    EXPECT_EQ(TabHibernationPolicy::evaluate(input).reason, TabHibernationPolicy::Reason::Audible);
    input.audible = false;
    input.pinned = false;
    input.manual_request = false;

    input.devtools = true;
    EXPECT_EQ(TabHibernationPolicy::evaluate(input).reason, TabHibernationPolicy::Reason::DevTools);
    input.devtools = false;
    input.dialog = true;
    EXPECT_EQ(TabHibernationPolicy::evaluate(input).reason, TabHibernationPolicy::Reason::Dialog);
    input.dialog = false;
    input.loading = true;
    EXPECT_EQ(TabHibernationPolicy::evaluate(input).reason, TabHibernationPolicy::Reason::Loading);
    input.loading = false;
    input.unrecoverable = true;
    input.manual_request = true;
    EXPECT_EQ(TabHibernationPolicy::evaluate(input).reason, TabHibernationPolicy::Reason::Unrecoverable);
    input.unrecoverable = false;
    EXPECT_EQ(TabHibernationPolicy::evaluate(input).reason, TabHibernationPolicy::Reason::Eligible);

    for (u8 value = 0; value <= to_underlying(TabHibernationPolicy::Reason::CaptureUnavailable); ++value)
        EXPECT(!TabHibernationPolicy::reason_description(static_cast<TabHibernationPolicy::Reason>(value)).is_empty());
}
