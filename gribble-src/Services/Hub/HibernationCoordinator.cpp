/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/NumericLimits.h>
#include <AK/Random.h>
#include <AK/ScopeGuard.h>
#include <Hub/Application.h>
#include <Hub/HibernationCoordinator.h>
#include <Hub/View.h>
#include <LibCore/EventLoop.h>
#include <LibWebCommon/HTML/SessionHistoryEntryDescriptor.h>
#include <LibWebCommon/HTML/FormStructureObservation.h>
#include <LibWebView/Application.h>
#include <LibWebView/BrowserOwnedNavigation.h>
#include <LibWebView/CanonicalBrowsingContextGroup.h>
#include <LibWebView/CanonicalDocument.h>
#include <LibWebView/CanonicalNavigable.h>
#include <LibWebView/CanonicalTraversable.h>
#include <LibWebView/Identity/Service.h>
#include <LibWebView/WorkerAgentManager.h>
#include <LibWebCommon/Loader/BrowserNavigationRequest.h>
#include <LibWebCommon/Loader/LoaderConfigSnapshot.h>
#include <LibWebCommon/Loader/SiteCompatibility.h>
#include <LibWebCommon/Loader/DocumentIdentity.h>

namespace Hub {

static constexpr auto prepare_timeout = AK::Duration::from_seconds(15);
static constexpr auto abort_timeout = AK::Duration::from_seconds(5);
static constexpr auto terminal_timeout = AK::Duration::from_seconds(5);

static bool same_child_identity(WebView::ChildIdentity const& left, WebView::ChildIdentity const& right)
{
    return left.child_id == right.child_id && left.pid == right.pid;
}

static u64 allocate_nonce()
{
    static u64 next_nonce = 0;
    VERIFY(next_nonce < NumericLimits<u64>::max());
    return ++next_nonce;
}

static bool identity_matches(Web::HTML::FormStructureObservation::FrameIdentity const& identity,
    Web::PageId page_id, Web::HTML::CrossProcessId traversable_id, Web::HTML::CrossProcessId document_id,
    Web::HTML::SessionHistoryEntryIdentity const& entry_identity, URL::URL const& url, URL::Origin const& origin)
{
    return identity.page_id == page_id && identity.navigable_id == traversable_id && identity.document_id == document_id
        && identity.history_entry_identity == entry_identity && identity.document_url == url
        && identity.document_origin == origin && identity.traversal_ordinal == 0;
}

static ErrorOr<void> validate_prepare_reply(WebView::HibernationPrepareReply const& reply,
    Web::PageId page_id, i64 window_id, i64 tab_id, u64 generation, u64 nonce,
    Web::HTML::CrossProcessId traversable_id, Web::HTML::CrossProcessId document_id,
    Web::HTML::SessionHistoryEntryIdentity const& entry_identity, URL::URL const& url, URL::Origin const& origin)
{
    if (!reply.captured)
        return Error::from_string_literal("This page has activity or state that cannot yet be saved safely");
    if (!reply.viewport_state.has_value() || reply.viewport_state->entry_identity != entry_identity)
        return Error::from_string_literal("The renderer did not capture the exact root history entry");

    auto const& activity = reply.activity;
    if (activity.session_window_id != window_id || activity.session_scope_id != nonce || activity.session_tab_id != tab_id
        || activity.host_generation != generation || activity.operation_nonce != nonce || activity.source_page_id != page_id
        || activity.frames.size() != 1)
        return Error::from_string_literal("The renderer activity proof does not identify the exact root operation");
    TRY(Web::HTML::FormStructureObservation::validate_activity_page_reply(activity, {}));
    auto const& activity_frame = activity.frames[0];
    if (!identity_matches(activity_frame.identity, page_id, traversable_id, document_id, entry_identity, url, origin)
        || activity_frame.status != Web::HTML::FormStructureObservation::Status::Complete
        || activity_frame.unsupported_reason != Web::HTML::FormStructureObservation::UnsupportedReason::None
        || activity_frame.has_dirty_fields)
        return Error::from_string_literal("The root activity proof is incomplete or unsafe");

    auto const& form_state = reply.form_state;
    if (form_state.session_window_id != window_id || form_state.session_scope_id != nonce || form_state.session_tab_id != tab_id
        || form_state.host_generation != generation || form_state.operation_nonce != nonce || form_state.source_page_id != page_id
        || form_state.frames.size() != 1)
        return Error::from_string_literal("The renderer form proof does not identify the exact root operation");
    TRY(Web::HTML::FormStructureObservation::validate_form_state_page_reply(form_state, {}));
    auto const& form_frame = form_state.frames[0];
    if (!identity_matches(form_frame.identity, page_id, traversable_id, document_id, entry_identity, url, origin)
        || form_frame.status != Web::HTML::FormStructureObservation::Status::Complete
        || form_frame.unsupported_reason != Web::HTML::FormStructureObservation::UnsupportedReason::None
        || !Web::HTML::FormStructureObservation::all_controls_are_default_state(form_frame.controls)
        || form_frame.visited_node_count > Web::HTML::FormStructureObservation::Limits {}.max_visited_nodes_per_frame)
        return Error::from_string_literal("The root form proof is incomplete or contains non-default state");
    return {};
}

static ErrorOr<void> apply_captured_scroll(WebView::SessionHistorySnapshot& history,
    Web::HTML::SessionHistoryEntryPersistedState const& viewport_state, Web::HTML::SessionHistoryEntryIdentity const& identity)
{
    if (viewport_state.entry_identity != identity)
        return Error::from_string_literal("Captured viewport state belongs to a different history entry");
    size_t matches = 0;
    for (auto& entry : history.entries) {
        if (Web::HTML::session_history_entry_identity(entry) != identity)
            continue;
        entry.scroll_position_data = viewport_state.scroll_position_data;
        ++matches;
    }
    if (matches != 1)
        return Error::from_string_literal("Captured viewport state did not match exactly one persisted entry");
    return {};
}

HibernationCoordinator::HibernationCoordinator(Application& application)
    : m_application(application)
{
}

NonnullRefPtr<HibernationCoordinator> HibernationCoordinator::create(Application& application)
{
    return adopt_ref(*new HibernationCoordinator(application));
}

HibernationCoordinator::~HibernationCoordinator()
{
    shutdown();
}

bool HibernationCoordinator::source_is_supported_for_hibernation(View const& view) const
{
    if (m_is_shutting_down || view.is_private() == WebView::IsPrivate::Yes || !view.logical_tab_identity().has_value()
        || !view.logical_window_id().has_value() || !view.has_traversable()) {
        dbgln("HIBERNATION_SOURCE_REFUSAL group=view shutdown={} private={} identity_present={} window_present={} traversable_present={}",
            m_is_shutting_down, view.is_private() == WebView::IsPrivate::Yes, view.logical_tab_identity().has_value(), view.logical_window_id().has_value(), view.has_traversable());
        return false;
    }
    auto& traversable = view.traversable();
    if (traversable.has_hibernation_unsafe_activity()) {
        dbgln("HIBERNATION_SOURCE_REFUSAL group=unsafe_activity present=true");
        return false;
    }
    auto root = traversable.find(traversable.id());
    auto root_present = root.has_value();
    auto root_is_top_level = root_present && root->is_top_level_traversable();
    auto root_has_no_children = root_present && root->children().is_empty();
    auto root_navigation_idle = root_present && root->ongoing_navigation().has<Empty>();
    auto root_has_no_active_load = root_present && !root->active_document_load().navigation_id.has_value();
    auto root_document_complete = root_present && root->active_document().is_completely_loaded();
    auto root_has_history_entry = root_present && !!root->active_session_history_entry();
    if (!root.has_value() || !root->is_top_level_traversable() || !root->children().is_empty()
        || !root->ongoing_navigation().has<Empty>() || root->active_document_load().navigation_id.has_value()
        || !root->active_document().is_completely_loaded() || !root->active_session_history_entry()) {
        dbgln("HIBERNATION_SOURCE_REFUSAL group=root_document present={} top_level={} no_children={} navigation_idle={} no_active_load={} document_complete={} has_history_entry={}",
            root_present, root_is_top_level, root_has_no_children, root_navigation_idle, root_has_no_active_load, root_document_complete, root_has_history_entry);
        return false;
    }
    auto& context = traversable.active_browsing_context();
    auto has_opener = !!context.opener_browsing_context();
    if (context.is_auxiliary() || context.opener_browsing_context()) {
        dbgln("HIBERNATION_SOURCE_REFUSAL group=browsing_context auxiliary={} has_opener={}", context.is_auxiliary(), has_opener);
        return false;
    }
    auto group = context.group();
    auto group_present = !!group;
    auto group_singleton = group_present && group->browsing_context_set().size() == 1;
    auto group_contains_context = group_present && group->browsing_context_set().contains(&context);
    if (!group || group->browsing_context_set().size() != 1 || !group->browsing_context_set().contains(&context)) {
        dbgln("HIBERNATION_SOURCE_REFUSAL group=browsing_context_group present={} singleton={} contains_context={}", group_present, group_singleton, group_contains_context);
        return false;
    }
    auto const& url = root->active_document_url();
    auto owner = root->active_document().browser_owned_navigation();
    auto owner_present = !!owner;
    auto owner_has_response = owner_present && owner->has_owned_response();
    auto owner_has_server = owner_present && !!owner->request_server();
    auto owner_has_request_id = owner_present && owner->original_request_id().has_value();
    auto owner_url_matches = owner_present && owner->request_data().url == url;
    auto url_is_http = url.scheme().is_one_of("http"sv, "https"sv);
    if (!owner || !owner->has_owned_response() || !owner->request_server() || !owner->original_request_id().has_value()
        || owner->request_data().url != url || !url.scheme().is_one_of("http"sv, "https"sv)) {
        dbgln("HIBERNATION_SOURCE_REFUSAL group=browser_owned_response owner_present={} owned_response={} server_present={} request_id_present={} url_matches={} http_scheme={}",
            owner_present, owner_has_response, owner_has_server, owner_has_request_id, owner_url_matches, url_is_http);
        return false;
    }
    auto const& page = view.page();
    auto page_is_open = page.is_open();
    auto page_displays_tab = page.displays_tab();
    auto has_devtools_client = view.has_devtools_client();
    auto page_traversable_matches = page_is_open && page.traversable().id() == traversable.id();
    auto client_is_private = page_is_open && page.client().is_private() == WebView::IsPrivate::Yes;
    auto client_is_open = page_is_open && page.client().is_open();
    auto client_hosts_worker = page_is_open && WebView::WorkerAgentManager::the().hosts_worker_for_hibernation(page.client());
    if (!page.is_open() || !page.displays_tab() || view.has_devtools_client() || page.traversable().id() != traversable.id()
        || page.client().is_private() == WebView::IsPrivate::Yes || !page.client().is_open()
        || WebView::WorkerAgentManager::the().hosts_worker_for_hibernation(page.client())) {
        dbgln("HIBERNATION_SOURCE_REFUSAL group=page_and_client page_open={} displays_tab={} has_devtools={} traversable_matches={} client_private={} client_open={} client_hosts_worker={}",
            page_is_open, page_displays_tab, has_devtools_client, page_traversable_matches, client_is_private, client_is_open, client_hosts_worker);
        return false;
    }
    size_t traversable_pages = 0;
    bool exact_traversable_page = false;
    traversable.for_each_hosting_page([&](WebView::WebContentPage& candidate) {
        ++traversable_pages;
        exact_traversable_page |= &candidate == &page;
    });
    if (traversable_pages != 1 || !exact_traversable_page) {
        dbgln("HIBERNATION_SOURCE_REFUSAL group=traversable_host_roster page_count={} exact_page={}", traversable_pages, exact_traversable_page);
        return false;
    }
    size_t client_pages = 0;
    bool exact_client_page = false;
    page.client().for_each_page([&](WebView::WebContentPage& candidate) {
        ++client_pages;
        exact_client_page |= &candidate == &page;
        return IterationDecision::Continue;
    });
    if (client_pages != 1 || !exact_client_page) {
        dbgln("HIBERNATION_SOURCE_REFUSAL group=client_host_roster page_count={} exact_page={}", client_pages, exact_client_page);
        return false;
    }
    return true;
}

bool HibernationCoordinator::has_active_operation_for_view(u64 view_id) const
{
    if (m_operation.has_value() && m_operation->view_id == view_id)
        return true;
    return m_wake_operations.contains(view_id);
}

ErrorOr<u64> HibernationCoordinator::begin(u64 view_id, Function<void(Result)> on_complete)
{
    if (!on_complete || m_is_shutting_down || m_is_admitting || m_operation.has_value())
        return Error::from_string_literal("A Hub hibernation operation is already active or the request is invalid");
    m_is_admitting = true;
    ArmedScopeGuard clear_admitting = [&] { m_is_admitting = false; };
    auto* view = m_application.find_view(view_id);
    if (!view || !source_is_supported_for_hibernation(*view))
        return Error::from_string_literal("The selected page is not an eligible isolated browser-owned GET");
    auto identity = *view->logical_tab_identity();
    auto window_id = *view->logical_window_id();
    auto& client = view->page().client();
    WebView::ChildIdentity child { client.child_id(), client.pid() };
    auto pinned = WebView::Application::process_manager().pinned_identity_for_child(child);
    if (!pinned.identity.has_value())
        return Error::from_string_literal("The renderer is not an exact wait-owned ProcessManager child");
    auto handle = TRY(WebView::HibernationProcessHandle::capture(child));
    if (handle.identity() != *pinned.identity)
        return Error::from_string_literal("The renderer identity changed while it was being pinned");

    auto journal = TRY(m_application.hibernation_journal_for_session(view->session()));
    auto existing = TRY(journal->load(identity));
    u64 source_generation = 1;
    if (existing.has_value())
        return Error::from_string_literal("A hibernation candidate already exists for this logical tab");
    if (!AK::is_within_range<i64>(source_generation) || source_generation >= static_cast<u64>(NumericLimits<i64>::max() - 1))
        return Error::from_string_literal("The logical tab generation cannot advance safely");

    auto nonce = allocate_nonce();
    if (nonce <= m_last_nonce || !AK::is_within_range<i64>(nonce))
        return Error::from_string_literal("The Hub hibernation operation nonce is exhausted");
    m_last_nonce = nonce;
    auto process_ticket = TRY(WebView::Application::process_manager().reserve_hibernation_operation(child, nonce));
    if (process_ticket.identity != handle.identity())
        return Error::from_string_literal("ProcessManager reserved a different child identity");

    auto root = view->traversable().find(view->traversable().id());
    VERIFY(root.has_value());
    auto entry = root->active_session_history_entry();
    VERIFY(entry);
    auto entry_identity = entry->identity();
    auto active_url = root->active_document_url();
    auto active_origin = root->active_document().origin();
    auto page_id = view->page().id();
    auto traversable_id = view->traversable().id();
    auto document_id = root->active_document().id();

    m_operation = Operation {
        .nonce = nonce,
        .view_id = view_id,
        .identity = identity,
        .window_id = window_id,
        .source_generation = source_generation,
        .process_ticket = process_ticket,
        .process_handle = move(handle),
        .client = &view->page().client(),
        .journal = journal,
        .page_id = page_id,
        .traversable_id = traversable_id,
        .document_id = document_id,
        .entry_identity = move(entry_identity),
        .active_url = move(active_url),
        .active_origin = move(active_origin),
        .timer = {},
        .on_complete = move(on_complete),
        .abort_message = {},
        .prepare_reply = {},
        .storage_snapshot = {},
        .history_snapshot = {},
        .committed_ticket = {},
    };
    view->set_hibernation_status(nonce, HibernationStatus::Preparing, {});
    clear_admitting.disarm();
    m_is_admitting = false;
    arm_timer(nonce, prepare_timeout, [](HibernationCoordinator& coordinator, u64 active_nonce) {
        coordinator.begin_abort(active_nonce, "Timed out while preparing the exact source page"sv);
    });

    auto weak_this = make_weak_ptr();
    auto prepare = m_operation->client->prepare_hibernation(
        page_id, window_id, identity.tab_id, source_generation, nonce, traversable_id, document_id, m_operation->entry_identity,
        [weak_this, nonce](auto reply) mutable {
            if (weak_this)
                weak_this->did_receive_prepared(nonce, move(reply));
        },
        [weak_this, nonce] {
            if (weak_this)
                weak_this->did_receive_resume_ack(nonce);
        });
    if (prepare.is_error()) {
        auto abandoned = WebView::Application::process_manager().abandon_unsubmitted_hibernation_reservation(m_operation->process_ticket);
        if (abandoned.is_error()) {
            settle(nonce, Outcome::RecoveryRequired, "A prepare request was not posted, but its exact process reservation could not be retired"sv);
            return nonce;
        }
        settle(nonce, Outcome::Refused, prepare.error().string_literal());
    }
    return nonce;
}

ErrorOr<Optional<HibernationCoordinator::WakePreparation>> HibernationCoordinator::prepare_wake(WebView::BrowsingSession& session, WebView::LogicalTabIdentity const& identity, WebView::SessionWindowId window_id, u64 view_id)
{
    if (m_is_shutting_down || m_is_admitting || m_wake_operations.contains(view_id)
        || session.is_private() == WebView::IsPrivate::Yes || !identity.is_valid() || window_id <= 0 || view_id == 0)
        return Error::from_string_literal("A candidate wake cannot be admitted for this session or view");

    m_is_admitting = true;
    ArmedScopeGuard clear_admitting = [&] { m_is_admitting = false; };
    auto journal = TRY(m_application.hibernation_journal_for_session(session));
    auto candidate = TRY(journal->load(identity));
    if (!candidate.has_value())
        return Optional<WakePreparation> {};
    auto prove_terminal = [](WebView::HibernationVerifiedProcessIdentity const& identity, bool may_terminate) -> ErrorOr<void> {
        auto handle = TRY(WebView::HibernationProcessHandle::probe(identity));
        if (!handle.has_value())
            return {};
        auto terminal = handle->is_terminal();
        if (terminal.is_error())
            return terminal.release_error();
        if (terminal.value())
            return {};
        if (!may_terminate)
            return Error::from_string_literal("The recorded renderer is still live; candidate wake remains closed");
        TRY(handle->request_forceful_termination());
        return Error::from_string_literal("Exact renderer termination was requested; candidate recovery remains pending until terminal state is observed. Retry opening this tab after the renderer exits.");
    };

    // Reconcile only phases for which the journal plus an exact persisted process identity authorizes a
    // transition. A still-live Hibernated or post-wake identity is never killed as part of ordinary open.
    if (candidate->phase == HibernationCandidatePhase::AwaitingRelease) {
        TRY(prove_terminal(candidate->ticket.source_process, true));
        TRY(journal->finish_release(Badge<HibernationCoordinator> {}, candidate->ticket));
        candidate = TRY(journal->load(identity));
        if (!candidate.has_value())
            return Error::from_string_literal("The release candidate disappeared during exact recovery");
    } else if (candidate->phase == HibernationCandidatePhase::PendingWake) {
        if (candidate->wake_process.has_value()) {
            TRY(prove_terminal(*candidate->wake_process, true));
            TRY(journal->recover_bound_wake_after_terminal(Badge<HibernationCoordinator> {}, *candidate));
            candidate = TRY(journal->load(identity));
            if (!candidate.has_value())
                return Error::from_string_literal("The pending wake candidate disappeared during exact recovery");
        } else {
            TRY(prove_terminal(candidate->ticket.source_process, false));
            if (!candidate->wake_nonce.has_value() || !candidate->wake_target_generation.has_value())
                return Error::from_string_literal("The pending wake has no exact unbound recovery nonce");
            HibernationWakeTicket stale_wake {
                .candidate = candidate->ticket,
                .wake_nonce = *candidate->wake_nonce,
                .target_generation = *candidate->wake_target_generation,
                .storage_revision = candidate->storage_revision,
                .storage_digest = candidate->session_storage.digest,
            };
            TRY(journal->abort_wake(Badge<HibernationCoordinator> {}, stale_wake));
            candidate = TRY(journal->load(identity));
            if (!candidate.has_value())
                return Error::from_string_literal("The pending wake candidate disappeared during exact recovery");
        }
    }
    if (candidate->phase != HibernationCandidatePhase::Hibernated)
        return Error::from_string_literal("A persisted hibernation candidate is not in a safely wakeable phase");
    TRY(prove_terminal(candidate->ticket.source_process, false));

    auto nonce = allocate_nonce();
    if (!nonce || nonce <= m_last_nonce || !AK::is_within_range<i64>(nonce))
        return Error::from_string_literal("The Hub wake operation nonce is exhausted");
    m_last_nonce = nonce;
    auto wake_ticket = TRY(journal->begin_wake(Badge<HibernationCoordinator> {}, identity, nonce));
    auto storage = WebView::StorageJar::create_from_session_storage_snapshot(candidate->session_storage);
    if (storage.is_error()) {
        auto reset = journal->abort_wake(Badge<HibernationCoordinator> {}, wake_ticket);
        if (reset.is_error())
            return Error::from_string_literal("The wake storage could not be restored and its exact pending claim could not be reset");
        return storage.release_error();
    }

    m_wake_operations.set(view_id, WakeOperation {
        .nonce = nonce,
        .view_id = view_id,
        .identity = identity,
        .window_id = window_id,
        .candidate = candidate->ticket,
        .wake_ticket = wake_ticket,
        .journal = move(journal),
        .storage_snapshot = candidate->session_storage,
        .history = candidate->history,
        .process_handle = {},
        .child = {},
        .page_id = {},
    });
    clear_admitting.disarm();
    m_is_admitting = false;
    return Optional<WakePreparation> { WakePreparation { nonce, storage.release_value() } };
}

ErrorOr<void> HibernationCoordinator::finish_wake_bootstrap(u64 view_id, u64 nonce)
{
    auto wake_it = m_wake_operations.find(view_id);
    if (wake_it == m_wake_operations.end() || wake_it->value.nonce != nonce)
        return Error::from_string_literal("The wake bootstrap no longer matches its exact Hub view and nonce");
    auto& operation = wake_it->value;
    auto* view = m_application.find_view(view_id);
    if (!view || view->logical_tab_identity() != Optional<WebView::LogicalTabIdentity> { operation.identity }
        || view->logical_window_id() != Optional<WebView::SessionWindowId> { operation.window_id }
        || view->is_private() == WebView::IsPrivate::Yes || !view->has_traversable() || !view->page().is_open()
        || !view->page().client().is_open() || view->page().traversable().id() != view->traversable().id())
        return Error::from_string_literal("The initialized wake view does not match the exact candidate binding");

    size_t hosted_pages = 0;
    bool exact_page = false;
    view->traversable().for_each_hosting_page([&](WebView::WebContentPage& page) {
        ++hosted_pages;
        exact_page |= &page == &view->page();
    });
    size_t client_pages = 0;
    bool exact_client_page = false;
    view->page().client().for_each_page([&](WebView::WebContentPage& page) {
        ++client_pages;
        exact_client_page |= &page == &view->page();
        return IterationDecision::Continue;
    });
    if (hosted_pages != 1 || !exact_page || client_pages != 1 || !exact_client_page || !view->page().displays_tab())
        return Error::from_string_literal("The wake renderer does not host exactly the restored root page");

    WebView::ChildIdentity child { view->page().client().child_id(), view->page().client().pid() };
    auto pinned = WebView::Application::process_manager().pinned_identity_for_child(child);
    if (!pinned.identity.has_value())
        return Error::from_string_literal("The wake renderer is not an exact wait-owned ProcessManager child");
    auto process_handle = TRY(WebView::HibernationProcessHandle::capture(child));
    if (process_handle.identity() != *pinned.identity)
        return Error::from_string_literal("The wake renderer identity changed during native process capture");
    auto terminal = process_handle.is_terminal();
    if (terminal.is_error() || terminal.value())
        return Error::from_string_literal("The exact wake renderer is not live for restoration");

    auto page_id = static_cast<i64>(view->page().id().value());
    operation.process_handle = move(process_handle);
    operation.child = child;
    operation.page_id = view->page().id();
    TRY(operation.journal->bind_wake_process(Badge<HibernationCoordinator> {}, operation.wake_ticket, *pinned.identity, page_id));
    operation.process_bound = true;

    if (operation.history.current_used_step_index >= operation.history.used_steps.size())
        return Error::from_string_literal("The persisted wake history has no current step");
    auto current_step = operation.history.used_steps[operation.history.current_used_step_index];
    auto target_entry = operation.history.entries.find_if([&](auto const& entry) { return entry.step == current_step; });
    if (target_entry == operation.history.entries.end() || !target_entry->url.scheme().is_one_of("http"sv, "https"sv)
        || target_entry->url.includes_credentials() || !target_entry->document_state.resource.has<Empty>()
        || target_entry->document_state.reload_pending || target_entry->document_state.reload_bypasses_cache)
        return Error::from_string_literal("The persisted wake target is not an eligible source-less HTTP(S) GET");

    auto candidate = TRY(operation.journal->load(operation.identity));
    if (!candidate.has_value() || candidate->phase != HibernationCandidatePhase::PendingWake
        || candidate->ticket != operation.candidate
        || candidate->wake_nonce != Optional<u64> { nonce }
        || candidate->wake_target_generation != Optional<u64> { operation.wake_ticket.target_generation }
        || candidate->wake_process != pinned.identity
        || candidate->wake_page_id != Optional<i64> { page_id })
        return Error::from_string_literal("The durable wake checkpoint no longer matches the exact candidate");
    auto encoded_identity = view->session().identity_service().encoded_document_identity_for_view(view_id, target_entry->url);
    if (encoded_identity.is_error())
        return encoded_identity.release_error();
    auto identity_snapshot = Web::Identity::DocumentIdentityCodec::decode(encoded_identity.value());
    auto compatibility_data = Web::SiteCompatibilityData::from_json(WebView::Application::the().site_compatibility_data());
    if (identity_snapshot.is_error() || compatibility_data.is_error())
        return Error::from_string_literal("The exact identity or site settings for the restored request are unavailable");
    auto identity = adopt_ref(*new Web::Identity::SharedDocumentIdentity(identity_snapshot.release_value()));
    auto compatibility = adopt_ref(*new Web::SharedSiteCompatibilityData(compatibility_data.release_value()));
    auto const& settings = WebView::Application::settings();
    Web::LoaderConfig loader_config {
        .user_agent = WebView::Application::the().user_agent_string(),
        .site_compatibility = move(compatibility),
        .preferred_languages = settings.languages(),
        .enable_global_privacy_control = settings.global_privacy_control() == WebView::GlobalPrivacyControl::Yes,
    };
    // This is a new history traversal from the bootstrap document. Fetch computes
    // its cookie context from that document and uses the history cache mode.
    auto const& bootstrap_origin = view->traversable().active_document().origin();
    HTTP::Cookie::SameSiteContext same_site_context {
        .status = bootstrap_origin.is_same_site(target_entry->url.origin()) ? HTTP::Cookie::SameSiteStatus::SameSite : HTTP::Cookie::SameSiteStatus::CrossSite,
        .is_top_level_navigation = true,
        .is_safe_method = true,
    };
    auto cache_mode = identity->identity.mode == Web::Identity::DocumentIdentityMode::Resolved ? HTTP::CacheMode::NoStore : HTTP::CacheMode::ForceCache;
    auto request = TRY(Web::Loader::create_browser_navigation_request(target_entry->url, loader_config, same_site_context, false, identity.ptr(), cache_mode));
    auto owner = TRY(WebView::BrowserOwnedNavigation::create(view->session(), move(request)));
    auto navigation_id = Utf16String::from_utf8(AK::generate_random_uuid());
    Web::HTML::BrowserOwnedHistoryNavigationContext history_context {
        .navigation_id = move(navigation_id),
        .document_identity = encoded_identity.release_value(),
        .browser_owned_get_network_seam = true,
    };
    auto weak_this = make_weak_ptr();
    auto wake_ticket = operation.wake_ticket;
    auto process_identity = operation.process_handle->identity();
    auto journal = operation.journal;
    auto wake_page_id = page_id;
    auto wake_page = *operation.page_id;
    auto fail_callback = [weak_this, view_id, nonce] {
        auto protector = weak_this.strong_ref();
        if (!protector)
            return;
        if (auto* failed_view = protector->m_application.find_view(view_id))
            failed_view->set_tab_restore_disposition(WebView::TabRestoreDisposition::FailedClosed,
                "This tab's saved recovery state could not be restored safely; no ordinary navigation was started."_string);
        auto aborted = protector->abort_wake_bootstrap(view_id, nonce);
        if (aborted.is_error()) {
            if (auto* failed_view = protector->m_application.find_view(view_id))
                failed_view->set_hibernation_status(nonce, HibernationStatus::RecoveryRequired, MUST(String::from_utf8(aborted.error().string_literal())));
        }
    };
    auto finish_callback = [weak_this, view_id, nonce, wake_ticket = move(wake_ticket), process_identity = move(process_identity), journal = move(journal), wake_page_id, wake_page]() mutable -> ErrorOr<void> {
        auto protector = weak_this.strong_ref();
        if (!protector)
            return Error::from_string_literal("The exact pending wake changed before its response was committed");
        auto current_wake = protector->m_wake_operations.find(view_id);
        if (current_wake == protector->m_wake_operations.end() || current_wake->value.nonce != nonce
            || !current_wake->value.process_bound || current_wake->value.page_id != Optional<Web::PageId> { wake_page })
            return Error::from_string_literal("The exact pending wake changed before its response was committed");
        auto* wake_view = protector->m_application.find_view(view_id);
        auto completed = journal->complete_wake(Badge<HibernationCoordinator> {}, wake_ticket, process_identity, wake_page_id);
        if (completed.is_error()) {
            if (wake_view) {
                wake_view->set_tab_restore_disposition(WebView::TabRestoreDisposition::FailedClosed,
                    "The restored page is waiting for its exact recovery state to be reconciled."_string);
                wake_view->set_hibernation_status(nonce, HibernationStatus::RecoveryRequired, MUST(String::from_utf8(completed.error().string_literal())));
            }
            return completed.release_error();
        }
        if (wake_view && wake_view->logical_tab_identity() == Optional<WebView::LogicalTabIdentity> { wake_ticket.candidate.logical_tab }) {
            // Hub owns the initial restore for this host for its entire lifetime. Changing this
            // to NativeSessionRestore here could race the UI's first description and replay it.
            wake_view->set_hibernation_status({}, HibernationStatus::Idle, {});
        }
        protector->m_wake_operations.remove(view_id);
        return {};
    };
    TRY(view->traversable().arm_wake_history_restore(Badge<Hub::HibernationCoordinator> {}, nonce, operation.history, move(history_context), move(owner), move(finish_callback), move(fail_callback)));
    auto restored = view->restore_session_history_from_snapshot(operation.history);
    if (restored.is_error())
        return restored.release_error();
    return {};
}

ErrorOr<void> HibernationCoordinator::abort_wake_bootstrap(u64 view_id, u64 nonce)
{
    auto wake_it = m_wake_operations.find(view_id);
    if (wake_it == m_wake_operations.end() || wake_it->value.nonce != nonce)
        return Error::from_string_literal("The wake bootstrap no longer matches its exact Hub view and nonce");
    auto& operation = wake_it->value;
    if (!operation.process_handle.has_value()) {
        auto* view = m_application.find_view(view_id);
        if (view && !view->has_traversable() && !operation.process_bound) {
            // Page creation failed before the restored jar was attached to a traversable.
            TRY(operation.journal->abort_wake(Badge<HibernationCoordinator> {}, operation.wake_ticket));
            m_wake_operations.remove(view_id);
            return {};
        }
        if (!view || !view->page().is_open() || !view->page().client().is_open())
            return Error::from_string_literal("The failed wake has no exact live renderer handle to retire");
        WebView::ChildIdentity child { view->page().client().child_id(), view->page().client().pid() };
        auto pinned = WebView::Application::process_manager().pinned_identity_for_child(child);
        if (!pinned.identity.has_value())
            return Error::from_string_literal("The failed wake renderer is no longer an exact wait-owned child");
        auto handle = TRY(WebView::HibernationProcessHandle::capture(child));
        if (handle.identity() != *pinned.identity)
            return Error::from_string_literal("The failed wake renderer identity changed before cleanup");
        operation.process_handle = move(handle);
        operation.child = child;
    }
    auto& handle = *operation.process_handle;
    auto terminal = handle.is_terminal();
    if (terminal.is_error())
        return terminal.release_error();
    if (!terminal.value()) {
        TRY(handle.request_forceful_termination());
        // This exact provisional wake renderer is being retired intentionally. Mark its verified
        // birth before yielding so early IPC death cleanup does not classify it as a user crash.
        m_application.m_expected_hibernation_source_exits.set(operation.child->child_id, handle.identity());
        operation.abort_requested = true;
        if (auto* view = m_application.find_view(view_id))
            view->set_hibernation_status(nonce, HibernationStatus::RecoveryRequired,
                "Exact wake renderer termination was requested; saved state remains pending until terminal state is observed."_string);
        return Error::from_string_literal("Failed wake renderer termination remains unproven; candidate stays pending recovery");
    }

    auto candidate = TRY(operation.journal->load(operation.identity));
    if (!candidate.has_value() || candidate->phase != HibernationCandidatePhase::PendingWake
        || candidate->ticket != operation.candidate || candidate->wake_nonce != Optional<u64> { nonce }
        || candidate->wake_target_generation != Optional<u64> { operation.wake_ticket.target_generation })
        return Error::from_string_literal("The failed wake candidate changed before exact terminal cleanup");
    if (candidate->wake_process.has_value()) {
        if (*candidate->wake_process != handle.identity() || !operation.page_id.has_value()
            || candidate->wake_page_id != Optional<i64> { static_cast<i64>(operation.page_id->value()) })
            return Error::from_string_literal("The failed wake candidate is bound to a different renderer");
        TRY(operation.journal->recover_bound_wake_after_terminal(Badge<HibernationCoordinator> {}, *candidate));
    } else {
        HibernationWakeTicket current_ticket {
            .candidate = candidate->ticket,
            .wake_nonce = *candidate->wake_nonce,
            .target_generation = *candidate->wake_target_generation,
            .storage_revision = candidate->storage_revision,
            .storage_digest = candidate->session_storage.digest,
        };
        TRY(operation.journal->abort_wake(Badge<HibernationCoordinator> {}, current_ticket));
    }
    if (auto* view = m_application.find_view(view_id)) {
        view->set_tab_restore_disposition(WebView::TabRestoreDisposition::FailedClosed,
            "This tab's saved recovery state could not be restored safely; no ordinary navigation was started."_string);
        view->set_candidate_wake_retry_ready(true);
    }
    m_wake_operations.remove(view_id);
    return {};
}

void HibernationCoordinator::view_will_be_destroyed(u64 view_id)
{
    if (m_operation.has_value() && m_operation->view_id == view_id && !m_operation->candidate_committed) {
        begin_abort(m_operation->nonce, "The Hub view is closing during hibernation"sv);
        return;
    }
    if (auto wake = m_wake_operations.find(view_id); wake != m_wake_operations.end())
        (void)abort_wake_bootstrap(view_id, wake->value.nonce);
}

void HibernationCoordinator::did_receive_prepared(u64 nonce, WebView::HibernationPrepareReply reply)
{
    if (!operation_is_current(nonce) || m_operation->prepare_reply.has_value())
        return;
    auto& operation = *m_operation;
    auto* view = m_application.find_view(operation.view_id);
    if (!view || !source_context_is_current(operation)) {
        begin_abort(nonce, "The Hub view changed before its prepare proof arrived"sv);
        return;
    }
    auto validated = validate_prepare_reply(reply, operation.page_id, operation.window_id, operation.identity.tab_id,
        operation.source_generation, nonce, operation.traversable_id, operation.document_id, operation.entry_identity,
        operation.active_url, operation.active_origin);
    if (validated.is_error()) {
        begin_abort(nonce, validated.error().string_literal());
        return;
    }
    operation.prepare_reply = move(reply);
    advance_if_stopped(nonce);
}

void HibernationCoordinator::did_receive_resume_ack(u64 nonce)
{
    if (!operation_is_current(nonce) || m_operation->phase != Operation::Phase::Aborting || m_operation->resume_acknowledged)
        return;
    auto& operation = *m_operation;
    auto acknowledged = WebView::Application::process_manager().acknowledge_hibernation_resume(operation.process_ticket);
    if (acknowledged.is_error()) {
        settle(nonce, Outcome::RecoveryRequired, "The renderer resumed but ProcessManager could not verify the exact resume acknowledgement"sv);
        return;
    }
    operation.resume_acknowledged = true;
    auto rearmed = WebView::Application::process_manager().rearm_hibernation_after_abort(operation.process_ticket);
    if (rearmed.is_error()) {
        settle(nonce, Outcome::RecoveryRequired, "The exact resumed renderer could not be rearmed"sv);
        return;
    }
    auto client_rearmed = operation.client->rearm_hibernation_prepare_after_abort(nonce);
    if (client_rearmed.is_error()) {
        settle(nonce, Outcome::RecoveryRequired, "The exact resumed renderer prepare latch could not be rearmed"sv);
        return;
    }
    settle(nonce, Outcome::Aborted, m_operation->abort_message.is_empty() ? "The page remains open because its state could not be saved safely"sv : m_operation->abort_message.bytes_as_string_view());
}

void HibernationCoordinator::process_state_observed(WebView::ProcessManager::ProcessStateObservation const& observation)
{
    if (!m_operation.has_value() || !same_child_identity(m_operation->process_ticket.child, observation.child))
        return;
    if (m_operation->phase == Operation::Phase::Preparing && observation.kind == WebView::ProcessManager::ProcessStateObservation::Kind::Stopped) {
        auto phase = WebView::Application::process_manager().hibernation_operation_phase(m_operation->process_ticket);
        if (phase == WebView::HibernationOperationPhase::Stopped) {
            m_operation->observed_stopped = true;
            advance_if_stopped(m_operation->nonce);
        }
    }
}

void HibernationCoordinator::advance_if_stopped(u64 nonce)
{
    if (!operation_is_current(nonce) || !m_operation->observed_stopped || !m_operation->prepare_reply.has_value())
        return;
    auto& operation = *m_operation;
    if (!source_context_is_current(operation)) {
        begin_abort(nonce, "The Hub source changed after the renderer stopped"sv);
        return;
    }
    auto* view = m_application.find_view(operation.view_id);
    if (!view) {
        begin_abort(nonce, "The source view closed while preparing hibernation"sv);
        return;
    }
    auto history = view->session_history_snapshot();
    if (auto scroll = apply_captured_scroll(history, *operation.prepare_reply->viewport_state, operation.entry_identity); scroll.is_error()) {
        begin_abort(nonce, scroll.error().string_literal());
        return;
    }
    if (auto valid = WebView::validate_snapshot_is_restorable(history.entries, history.used_steps, history.current_used_step_index); valid.is_error()) {
        begin_abort(nonce, valid.error().string_literal());
        return;
    }
    if (auto storable = Ladybird::validate_session_history_snapshot_storable(history); storable.is_error()) {
        begin_abort(nonce, storable.error().string_literal());
        return;
    }
    auto entry = history.entries.find_if([&](auto const& candidate) { return Web::HTML::session_history_entry_identity(candidate) == operation.entry_identity; });
    auto current_step_index = history.current_used_step_index;
    if (current_step_index >= history.used_steps.size()) {
        begin_abort(nonce, "The canonical history snapshot has no current step"sv);
        return;
    }
    auto current_step = history.used_steps[current_step_index];
    if (entry == history.entries.end() || entry->step != current_step || entry->url != operation.active_url) {
        begin_abort(nonce, "The canonical current history entry changed during capture"sv);
        return;
    }
    auto storage = view->traversable().session_storage().snapshot_session_storage();
    if (storage.is_error()) {
        begin_abort(nonce, storage.error().string_literal());
        return;
    }
    operation.history_snapshot = move(history);
    operation.storage_snapshot = storage.release_value();
    commit_and_release(nonce);
}

void HibernationCoordinator::commit_and_release(u64 nonce)
{
    if (!operation_is_current(nonce) || !m_operation->history_snapshot.has_value() || !m_operation->storage_snapshot.has_value())
        return;
    auto& operation = *m_operation;
    auto* view = m_application.find_view(operation.view_id);
    if (!view || !source_context_is_current(operation)) {
        begin_abort(nonce, "The exact Hub source changed before durable candidate commit"sv);
        return;
    }
    auto current_entry = operation.history_snapshot->entries.find_if([&](auto const& entry) { return Web::HTML::session_history_entry_identity(entry) == operation.entry_identity; });
    if (current_entry == operation.history_snapshot->entries.end()) {
        begin_abort(nonce, "The exact history entry disappeared before durable candidate commit"sv);
        return;
    }
    auto ticket = HibernationCandidateTicket {
        .logical_tab = operation.identity,
        .source_generation = operation.source_generation,
        .target_generation = operation.source_generation + 1,
        .operation_nonce = nonce,
        .source_process = operation.process_ticket.identity,
        .source_page_id = static_cast<i64>(operation.page_id.value()),
    };
    auto journal = m_application.hibernation_journal_for_session(view->session());
    if (journal.is_error()) {
        begin_abort(nonce, "The candidate journal is unavailable"sv);
        return;
    }
    auto committed = journal.value()->begin_release(Badge<HibernationCoordinator> {}, ticket,
        *operation.storage_snapshot, *operation.history_snapshot, current_entry->document_state.navigation_same_site_status);
    if (committed.is_error()) {
        begin_abort(nonce, committed.error().string_literal());
        return;
    }
    operation.candidate_committed = true;
    operation.committed_ticket = ticket;
    operation.phase = Operation::Phase::CommittedPendingTerminal;
    if (operation.timer)
        operation.timer->stop();
    auto& process_manager = WebView::Application::process_manager();
    operation.expected_exit_registered = true;
    m_application.m_expected_hibernation_source_exits.set(
        operation.process_ticket.child.child_id, operation.process_ticket.identity);
    auto process_commit = process_manager.commit_hibernation_operation(operation.process_ticket);
    if (process_commit.is_error()) {
        // The candidate is already durable. Never resume this exact stopped renderer on an
        // ambiguous ProcessManager commit; use its pinned pidfs handle and wait for PM terminal.
        (void)operation.process_handle.request_forceful_termination();
        settle(nonce, Outcome::CommittedPendingRecovery, "The candidate is durable but ProcessManager could not commit exact renderer release"sv);
        return;
    }
    auto terminate = process_manager.terminate_committed_hibernation_child(operation.process_ticket);
    if (terminate.is_error()) {
        (void)operation.process_handle.request_forceful_termination();
        settle(nonce, Outcome::CommittedPendingRecovery, "The candidate is durable but exact renderer termination could not be requested"sv);
        return;
    }
    arm_timer(nonce, terminal_timeout, [](HibernationCoordinator& coordinator, u64 active_nonce) {
        if (coordinator.operation_is_current(active_nonce))
            coordinator.settle(active_nonce, Outcome::CommittedPendingRecovery, "The candidate is durable; exact renderer termination has not yet been observed"sv);
    });
}

void HibernationCoordinator::process_exited(WebView::ChildIdentity child, Optional<int>)
{
    if (m_operation.has_value() && same_child_identity(m_operation->process_ticket.child, child)) {
        auto nonce = m_operation->nonce;
        m_operation->terminal_observed = true;
        if (m_operation->candidate_committed)
            finish_after_terminal(nonce);
        else
            settle(nonce, Outcome::RecoveryRequired, "The renderer exited before the candidate commit completed"sv);
        return;
    }

    Optional<u64> failed_wake_view_id;
    Optional<u64> failed_wake_nonce;
    for (auto const& [view_id, operation] : m_wake_operations) {
        if (operation.child.has_value() && same_child_identity(*operation.child, child)) {
            failed_wake_view_id = view_id;
            failed_wake_nonce = operation.nonce;
            break;
        }
    }
    if (failed_wake_view_id.has_value() && failed_wake_nonce.has_value()) {
        if (auto* view = m_application.find_view(*failed_wake_view_id))
            view->set_tab_restore_disposition(WebView::TabRestoreDisposition::FailedClosed,
                "The wake renderer exited before its saved page was safely restored; no ordinary navigation was started."_string);
        auto result = abort_wake_bootstrap(*failed_wake_view_id, *failed_wake_nonce);
        if (result.is_error())
            return;
        if (auto* view = m_application.find_view(*failed_wake_view_id))
            view->set_hibernation_status({}, HibernationStatus::Idle, {});
    }
}

void HibernationCoordinator::process_observation_lost(WebView::ChildIdentity child, int)
{
    for (auto const& [view_id, operation] : m_wake_operations) {
        if (!operation.child.has_value() || !same_child_identity(*operation.child, child))
            continue;
        if (auto* view = m_application.find_view(view_id)) {
            view->set_tab_restore_disposition(WebView::TabRestoreDisposition::FailedClosed,
                "This tab's saved recovery state is waiting for exact renderer reconciliation."_string);
            view->set_hibernation_status(operation.nonce, HibernationStatus::RecoveryRequired,
                "The exact wake renderer's terminal state could not be observed; saved data remains pending."_string);
        }
        return;
    }
    if (!m_operation.has_value() || !same_child_identity(m_operation->process_ticket.child, child))
        return;
    auto nonce = m_operation->nonce;
    if (m_operation->candidate_committed)
        settle(nonce, Outcome::CommittedPendingRecovery, "The candidate is durable but ProcessManager lost exact terminal observation"sv);
    else
        begin_abort(nonce, "ProcessManager could not verify the renderer state"sv);
}

void HibernationCoordinator::finish_after_terminal(u64 nonce)
{
    if (!operation_is_current(nonce) || !m_operation->candidate_committed || !m_operation->committed_ticket.has_value())
        return;
    auto& operation = *m_operation;
    if (operation.journal->finish_release(Badge<HibernationCoordinator> {}, *operation.committed_ticket).is_error()) {
        settle(nonce, Outcome::CommittedPendingRecovery, "The renderer is terminal but durable candidate release finalization failed"sv);
        return;
    }
    auto finished = WebView::Application::process_manager().finish_hibernation_operation(operation.process_ticket);
    if (finished.is_error()) {
        settle(nonce, Outcome::CommittedPendingRecovery, "The renderer is terminal and candidate is durable, but ProcessManager could not retire the operation"sv);
        return;
    }
    settle(nonce, Outcome::Hibernated, "The page was hibernated after durable state capture and exact renderer termination"sv);
}

ErrorOr<void> HibernationCoordinator::cancel(u64 view_id, u64 nonce)
{
    if (!operation_is_current(nonce) || m_operation->view_id != view_id)
        return Error::from_string_literal("Hibernation operation is no longer active");
    if (m_operation->candidate_committed)
        return Error::from_string_literal("A committed hibernation candidate cannot be canceled or resumed");
    begin_abort(nonce, "Hibernation was canceled by the native UI"sv);
    return {};
}

void HibernationCoordinator::begin_abort(u64 nonce, StringView reason)
{
    if (!operation_is_current(nonce) || m_operation->phase == Operation::Phase::Aborting)
        return;
    auto& operation = *m_operation;
    if (operation.candidate_committed) {
        settle(nonce, Outcome::CommittedPendingRecovery, "The candidate is committed and cannot be rolled back"sv);
        return;
    }
    operation.phase = Operation::Phase::Aborting;
    operation.abort_message = MUST(String::from_utf8(reason));
    if (auto* view = m_application.find_view(operation.view_id))
        view->set_hibernation_status(nonce, HibernationStatus::Aborting, operation.abort_message);
    auto& process_manager = WebView::Application::process_manager();
    auto phase = process_manager.hibernation_operation_phase(operation.process_ticket);
    if (!phase.has_value() || *phase == WebView::HibernationOperationPhase::Unverifiable || *phase == WebView::HibernationOperationPhase::Terminal) {
        if (phase == WebView::HibernationOperationPhase::Terminal) {
            operation.terminal_observed = true;
            settle(nonce, Outcome::RecoveryRequired, "The exact renderer terminated before its resume acknowledgement"sv);
            return;
        }
        (void)operation.process_handle.request_forceful_termination();
        settle(nonce, Outcome::RecoveryRequired, "The exact renderer phase cannot be safely resumed"sv);
        return;
    }
    auto abort = process_manager.request_hibernation_abort(operation.process_ticket);
    if (abort.is_error()) {
        (void)operation.process_handle.request_forceful_termination();
        settle(nonce, Outcome::RecoveryRequired, "The exact renderer could not be safely resumed after refusal"sv);
        return;
    }
    arm_timer(nonce, abort_timeout, [](HibernationCoordinator& coordinator, u64 active_nonce) {
        if (!coordinator.operation_is_current(active_nonce) || coordinator.m_operation->resume_acknowledged)
            return;
        auto& operation = *coordinator.m_operation;
        auto terminal = operation.process_handle.is_terminal();
        if (!terminal.is_error() && terminal.value()) {
            operation.terminal_observed = true;
            coordinator.settle(active_nonce, Outcome::RecoveryRequired, "The exact renderer terminated before its resume acknowledgement"sv);
            return;
        }
        auto termination = operation.process_handle.request_forceful_termination();
        auto message = termination.is_error()
            ? MUST(String::formatted("Timed out waiting for resume acknowledgement; exact renderer termination request failed: {}", termination.error()))
            : "Timed out waiting for resume acknowledgement; exact renderer termination was requested"_string;
        if (auto* view = coordinator.m_application.find_view(operation.view_id))
            view->set_hibernation_status(active_nonce, HibernationStatus::RecoveryRequired, move(message));
    });
}

void HibernationCoordinator::settle(u64 nonce, Outcome outcome, StringView message)
{
    if (!operation_is_current(nonce))
        return;
    auto& active_operation = *m_operation;
    if (active_operation.timer)
        active_operation.timer->stop();

    // A durable candidate is not a completed hibernation until the exact process monitor reports exit.
    // Keep the ticket, pidfs handle, and callback alive so a late exact exit can still finalize it.
    if (active_operation.candidate_committed && !active_operation.terminal_observed
        && (outcome == Outcome::CommittedPendingRecovery || outcome == Outcome::RecoveryRequired)) {
        if (auto* view = m_application.find_view(active_operation.view_id))
            view->set_hibernation_status(nonce,
                outcome == Outcome::CommittedPendingRecovery ? HibernationStatus::CommittedPendingRecovery : HibernationStatus::RecoveryRequired,
                MUST(String::from_utf8(message)));
        return;
    }

    // A precommit abort is complete only after the matching resume acknowledgement (or exact terminal if it
    // could not be resumed). Unknown phase/error paths retain the operation for explicit recovery.
    if (!active_operation.candidate_committed && outcome == Outcome::RecoveryRequired && !active_operation.terminal_observed) {
        if (auto* view = m_application.find_view(active_operation.view_id))
            view->set_hibernation_status(nonce, HibernationStatus::RecoveryRequired, MUST(String::from_utf8(message)));
        return;
    }

    auto operation = m_operation.release_value();
    if (auto* view = m_application.find_view(operation.view_id))
        view->set_hibernation_status({}, HibernationStatus::Idle, {});
    if (operation.on_complete)
        operation.on_complete({ nonce, outcome, MUST(String::from_utf8(message)) });
}

bool HibernationCoordinator::matches_expected_source_exit(WebView::ChildIdentity child) const
{
    return m_operation.has_value() && m_operation->candidate_committed && m_operation->expected_exit_registered
        && same_child_identity(m_operation->process_ticket.child, child);
}

bool HibernationCoordinator::operation_is_current(u64 nonce) const
{
    return m_operation.has_value() && m_operation->nonce == nonce;
}

bool HibernationCoordinator::source_context_is_current(Operation const& operation) const
{
    auto* view = m_application.find_view(operation.view_id);
    if (!view || view->logical_tab_identity() != operation.identity || view->logical_window_id() != operation.window_id
        || !view->has_traversable() || !view->page().is_open() || !view->page().client().is_open()
        || view->page().id() != operation.page_id || &view->page().client() != operation.client.ptr())
        return false;
    auto root = view->traversable().find(operation.traversable_id);
    return view->traversable().id() == operation.traversable_id && root.has_value()
        && root->active_document().id() == operation.document_id && root->active_document_url() == operation.active_url
        && root->active_document().origin() == operation.active_origin && root->active_session_history_entry()
        && root->active_session_history_entry()->identity() == operation.entry_identity
        && source_is_supported_for_hibernation(*view);
}

void HibernationCoordinator::arm_timer(u64 nonce, AK::Duration duration, Function<void(HibernationCoordinator&, u64)> callback)
{
    if (!operation_is_current(nonce))
        return;
    if (m_operation->timer)
        m_operation->timer->stop();
    auto weak_this = make_weak_ptr();
    m_operation->timer = Core::Timer::create_single_shot(duration, [weak_this, nonce, callback = move(callback)] {
        if (weak_this)
            callback(*weak_this, nonce);
    });
    m_operation->timer->start();
}

void HibernationCoordinator::shutdown()
{
    m_is_shutting_down = true;
    if (m_operation.has_value()) {
        if (m_operation->timer)
            m_operation->timer->stop();
        if (!m_operation->candidate_committed)
            begin_abort(m_operation->nonce, "Hub is shutting down during hibernation"sv);
        // Shutdown cannot leave a stopped child behind. If normal abort cannot complete now, terminate
        // only the retained exact pidfs identity; ProcessManager still owns/reports the wait result.
        if (m_operation.has_value())
            (void)m_operation->process_handle.request_forceful_termination();
    }
    for (auto& [_, operation] : m_wake_operations) {
        if (operation.process_handle.has_value())
            (void)operation.process_handle->request_forceful_termination();
    }
}

}
