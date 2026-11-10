/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/NumericLimits.h>
#include <AK/Random.h>
#include <AK/ScopeGuard.h>
#include <AK/Time.h>
#include <LibCore/EventLoop.h>
#include <LibCore/Process.h>
#include <LibIPC/Encoder.h>
#include <LibIPC/Message.h>
#include <LibWeb/HTML/SessionHistoryEntry.h>
#include <LibWebCommon/Loader/BrowserNavigationRequest.h>
#include <LibWebCommon/Loader/DocumentIdentity.h>
#include <LibWebCommon/Loader/LoaderConfigSnapshot.h>
#include <LibWebCommon/Loader/SiteCompatibility.h>
#include <LibWebView/BrowserOwnedNavigation.h>
#include <LibWebView/BrowsingSession.h>
#include <LibWebView/CanonicalDocument.h>
#include <LibWebView/CanonicalBrowsingContextGroup.h>
#include <LibWebView/CanonicalNavigable.h>
#include <LibWebView/CanonicalTraversable.h>
#include <LibWebView/HibernationCoordinator.h>
#include <LibWebView/Application.h>
#include <LibWebView/HibernationProcessHandle.h>
#include <LibWebView/Identity/Service.h>
#include <LibWebView/SessionHistorySnapshotStorage.h>
#include <LibWebView/TabHostRegistry.h>
#include <LibWebView/TabModelSnapshot.h>
#include <LibWebView/ViewImplementation.h>
#include <LibWebView/WebContentClient.h>

namespace WebView {

static constexpr auto prepare_timeout = AK::Duration::from_seconds(15);
static constexpr auto abort_timeout = AK::Duration::from_seconds(5);
static constexpr auto terminal_cleanup_timeout = AK::Duration::from_seconds(5);

static Optional<Web::HTML::SessionHistoryEntryDescriptor> current_history_entry(SessionHistorySnapshot const& history)
{
    if (history.current_used_step_index >= history.used_steps.size())
        return {};
    auto current_step = history.used_steps[history.current_used_step_index];
    auto entry = history.entries.find_if([&](auto const& candidate) { return candidate.step == current_step; });
    if (entry == history.entries.end())
        return {};
    return *entry;
}

static bool matches_live_checkpoint_preimage(HibernationCandidateRecord const& candidate, HibernationCandidateRecord const& expected)
{
    return candidate.ticket == expected.ticket
        && candidate.phase == HibernationCandidatePhase::LiveCheckpoint
        && expected.phase == HibernationCandidatePhase::LiveCheckpoint
        && candidate.session_storage.digest == expected.session_storage.digest
        && candidate.session_storage.payload.bytes() == expected.session_storage.payload.bytes()
        && candidate.storage_revision == expected.storage_revision
        && !candidate.history_current_used_step_index.has_value()
        && !expected.history_current_used_step_index.has_value()
        && !candidate.history.has_value()
        && !expected.history.has_value()
        && candidate.wake_nonce == expected.wake_nonce
        && candidate.wake_target_generation == expected.wake_target_generation
        && candidate.wake_process == expected.wake_process
        && candidate.wake_page_id == expected.wake_page_id;
}

static bool identity_matches_hibernation_request(Web::HTML::FormStructureObservation::FrameIdentity const& identity,
    HibernationCoordinator::Request const& request, URL::URL const& active_url, URL::Origin const& active_origin)
{
    return identity.page_id == request.page_id
        && identity.navigable_id == request.traversable_id
        && identity.document_id == request.document_id
        && identity.history_entry_identity == request.entry_identity
        && identity.document_url == active_url
        && identity.document_origin == active_origin
        && identity.traversal_ordinal == 0;
}

static ErrorOr<void> validate_prepare_proofs(HibernationPrepareReply const& reply, HibernationCoordinator::Request const& request,
    URL::URL const& active_url, URL::Origin const& active_origin, u64 operation_nonce)
{
    if (!reply.captured || !reply.viewport_state.has_value() || reply.viewport_state->entry_identity != request.entry_identity)
        return Error::from_string_literal("Prepare reply did not contain the exact root viewport snapshot");

    auto const& activity = reply.activity;
    if (activity.session_window_id != request.window_id || activity.session_scope_id != operation_nonce
        || activity.session_tab_id != request.tab_id || activity.host_generation != request.host_generation
        || activity.operation_nonce != operation_nonce || activity.source_page_id != request.page_id || activity.frames.size() != 1)
        return Error::from_string_literal("Prepare activity proof has mismatched operation identity or frame count");
    TRY(Web::HTML::FormStructureObservation::validate_activity_page_reply(activity, {}));
    auto const& activity_frame = activity.frames[0];
    if (!identity_matches_hibernation_request(activity_frame.identity, request, active_url, active_origin)
        || activity_frame.status != Web::HTML::FormStructureObservation::Status::Complete
        || activity_frame.unsupported_reason != Web::HTML::FormStructureObservation::UnsupportedReason::None
        || activity_frame.has_dirty_fields)
        return Error::from_string_literal("Prepare activity proof is not a clean exact root-document observation");

    auto const& form_state = reply.form_state;
    if (form_state.session_window_id != request.window_id || form_state.session_scope_id != operation_nonce
        || form_state.session_tab_id != request.tab_id || form_state.host_generation != request.host_generation
        || form_state.operation_nonce != operation_nonce || form_state.source_page_id != request.page_id || form_state.frames.size() != 1)
        return Error::from_string_literal("Prepare form proof has mismatched operation identity or frame count");
    TRY(Web::HTML::FormStructureObservation::validate_form_state_page_reply(form_state, {}));
    auto const& form_frame = form_state.frames[0];
    if (!identity_matches_hibernation_request(form_frame.identity, request, active_url, active_origin)
        || form_frame.status != Web::HTML::FormStructureObservation::Status::Complete
        || form_frame.unsupported_reason != Web::HTML::FormStructureObservation::UnsupportedReason::None
        || !Web::HTML::FormStructureObservation::all_controls_are_default_state(form_frame.controls)
        || form_frame.visited_node_count > Web::HTML::FormStructureObservation::Limits {}.max_visited_nodes_per_frame)
        return Error::from_string_literal("Prepare form proof is not a complete, pristine exact root-document observation");
    return {};
}

static ErrorOr<void> update_captured_root_scroll(SessionHistorySnapshot& history, Web::HTML::SessionHistoryEntryPersistedState const& viewport_state, Web::HTML::SessionHistoryEntryIdentity const& expected_identity)
{
    if (viewport_state.entry_identity != expected_identity)
        return Error::from_string_literal("Prepared viewport state is for a different history entry");

    size_t matches = 0;
    for (auto& entry : history.entries) {
        if (Web::HTML::session_history_entry_identity(entry) != expected_identity)
            continue;
        entry.scroll_position_data = viewport_state.scroll_position_data;
        ++matches;
    }
    if (matches != 1)
        return Error::from_string_literal("Prepared root history identity was not unique in canonical history");
    return {};
}

static ErrorOr<TabModelSnapshot> snapshot_with_lifecycle(TabModelSnapshot const& source, SessionTabId tab_id, TabLifecycle lifecycle, u64 generation)
{
    auto snapshot = source;
    auto tab = snapshot.tabs.find_if([&](auto const& candidate) { return candidate.record.id == tab_id; });
    if (tab == snapshot.tabs.end())
        return Error::from_string_literal("Hibernation topology no longer contains its source tab");
    tab->record.lifecycle = lifecycle;
    tab->record.generation = generation;
    // Encoding here applies the same size/topology validator used by persistence before we expose a candidate.
    (void)TRY(snapshot.encode());
    return snapshot;
}

static ErrorOr<void> encode_hibernation_history_entry(IPC::Encoder& encoder, Web::HTML::SessionHistoryEntryDescriptor const& entry)
{
    TRY(encoder.encode(entry));
    TRY(encoder.encode(entry.document_state.nested_histories.size()));
    for (auto const& nested_history : entry.document_state.nested_histories) {
        TRY(encoder.encode(nested_history.id));
        TRY(encoder.encode(nested_history.entries.size()));
        for (auto const& nested_entry : nested_history.entries)
            TRY(encode_hibernation_history_entry(encoder, nested_entry));
    }
    return {};
}

static ErrorOr<IPC::MessageDataType> encode_hibernation_history(SessionHistorySnapshot const& history)
{
    IPC::MessageBuffer buffer;
    IPC::Encoder encoder { buffer };
    TRY(encoder.encode(history.current_used_step_index));
    TRY(encoder.encode(history.used_steps.size()));
    for (auto step : history.used_steps)
        TRY(encoder.encode(step));
    TRY(encoder.encode(history.entries.size()));
    for (auto const& entry : history.entries)
        TRY(encode_hibernation_history_entry(encoder, entry));
    return buffer.take_data();
}

HibernationCoordinator::HibernationCoordinator(BrowsingSession& session)
    : m_session(session)
{
}

NonnullRefPtr<HibernationCoordinator> HibernationCoordinator::create(BrowsingSession& session)
{
    return adopt_ref(*new HibernationCoordinator(session));
}

bool HibernationCoordinator::source_is_supported_for_hibernation(ViewImplementation const& view) const
{
    if (m_is_shutting_down || &view.session() != &m_session || view.is_private() == IsPrivate::Yes || !view.has_traversable())
        return false;

    auto& traversable = view.traversable();
    if (traversable.has_hibernation_unsafe_activity())
        return false;
    auto root = traversable.find(traversable.id());
    if (!root.has_value() || !root->is_top_level_traversable() || !root->children().is_empty()
        || !root->ongoing_navigation().has<Empty>() || root->active_document_load().navigation_id.has_value()
        || !root->active_document().is_completely_loaded() || !root->active_session_history_entry())
        return false;

    auto& browsing_context = traversable.active_browsing_context();
    if (browsing_context.is_auxiliary() || browsing_context.opener_browsing_context())
        return false;
    auto group = browsing_context.group();
    if (!group || group->browsing_context_set().size() != 1 || !group->browsing_context_set().contains(&browsing_context))
        return false;

    auto owner = root->active_document().browser_owned_navigation();
    auto const& active_url = root->active_document_url();
    if (!owner || !owner->has_owned_response() || !owner->request_server() || !owner->original_request_id().has_value()
        || owner->request_data().url != active_url || (active_url.scheme() != "http"sv && active_url.scheme() != "https"sv))
        return false;

    auto& page = view.page();
    if (!page.is_open() || !page.displays_tab() || view.has_devtools_client() || page.traversable().id() != traversable.id()
        || page.client().is_private() == IsPrivate::Yes || !page.client().is_open())
        return false;

    size_t traversable_page_count = 0;
    bool exact_traversable_page = false;
    traversable.for_each_hosting_page([&](WebContentPage& hosting_page) {
        ++traversable_page_count;
        exact_traversable_page |= &hosting_page == &page;
    });
    if (traversable_page_count != 1 || !exact_traversable_page)
        return false;

    size_t client_page_count = 0;
    bool exact_client_page = false;
    page.client().for_each_page([&](WebContentPage& client_page) {
        ++client_page_count;
        exact_client_page |= &client_page == &page;
        return IterationDecision::Continue;
    });
    return client_page_count == 1 && exact_client_page;
}

bool HibernationCoordinator::matches_committed_source_ticket(HibernationCandidateTicket const& ticket) const
{
    if (!m_operation.has_value() || !m_operation->candidate_committed || !m_operation->expected_exit_marking
        || m_operation->expected_exit_marked)
        return false;
    auto const& operation = *m_operation;
    return ticket.window_id == operation.request.window_id && ticket.tab_id == operation.request.tab_id
        && ticket.source_generation == operation.request.host_generation && ticket.target_generation == operation.request.host_generation + 1
        && ticket.operation_nonce == operation.process_ticket.nonce && ticket.source_process == operation.process_ticket.identity
        && ticket.source_page_id == static_cast<i64>(operation.request.page_id.value());
}

HibernationCoordinator::~HibernationCoordinator()
{
    if (m_operation.has_value() && m_operation->timer)
        m_operation->timer->stop();
}

u64 HibernationCoordinator::allocate_operation_nonce()
{
    static u64 next_nonce = 0;
    VERIFY(next_nonce < NumericLimits<u64>::max());
    return ++next_nonce;
}

ErrorOr<void> HibernationCoordinator::validate_request(Request const& request) const
{
    if (m_is_shutting_down || m_session.is_private() == IsPrivate::Yes || !m_session.session_store || !m_session.session_store->is_persistent())
        return Error::from_string_literal("Hibernation requires a live normal persistent session");
    if (!request.view || !request.hard_protections_are_clear || !request.fence_and_flush_live_window_topology
        || !request.release_live_window_fence || !request.mark_expected_source_death || !request.on_complete)
        return Error::from_string_literal("Hibernation source hooks are incomplete");
    if (request.window_id <= 0 || request.tab_id <= 0 || request.host_generation == 0 || request.page_id.value() == 0
        || request.traversable_id.namespace_id == 0 || request.traversable_id.local_id == 0
        || request.document_id.namespace_id == 0 || request.document_id.local_id == 0
        || request.entry_identity.document_state_id.namespace_id == 0 || request.entry_identity.document_state_id.local_id == 0
        || request.entry_identity.navigation_api_id.is_empty())
        return Error::from_string_literal("Hibernation source identity is incomplete");

    auto& view = *request.view;
    if (&view.session() != &m_session || view.is_private() == IsPrivate::Yes || view.session_tab_id() != request.tab_id || !view.has_traversable())
        return Error::from_string_literal("Hibernation view does not belong to the requested normal session tab");
    if (!source_is_supported_for_hibernation(view))
        return Error::from_string_literal("Hibernation source is not an exclusive browser-owned root GET with no related activity");
    if (!request.client || &request.client->session() != &m_session || request.client->is_private() == IsPrivate::Yes || !request.client->is_open())
        return Error::from_string_literal("Hibernation WebContent client is not live in this session");
    auto const& page = view.page();
    if (!page.is_open() || page.id() != request.page_id || &page.client() != request.client.ptr())
        return Error::from_string_literal("Hibernation page is not hosted by the exact WebContent client");

    auto const* model_record = m_session.tab_model().tab(request.tab_id);
    if (!model_record || model_record->window_id != request.window_id || model_record->lifecycle != TabLifecycle::Live
        || model_record->generation != request.host_generation || model_record->keep_awake)
        return Error::from_string_literal("Hibernation tab lifecycle or generation is not eligible");

    auto& traversable = view.traversable();
    if (traversable.id() != request.traversable_id)
        return Error::from_string_literal("Hibernation traversable identity changed");
    auto root = traversable.find(request.traversable_id);
    if (!root.has_value() || root->active_document().id() != request.document_id || !root->active_session_history_entry()
        || root->active_session_history_entry()->identity() != request.entry_identity)
        return Error::from_string_literal("Hibernation canonical root document or history entry changed");
    auto url = root->active_document_url();
    if (url.scheme() != "http"sv && url.scheme() != "https"sv)
        return Error::from_string_literal("Hibernation source is not an HTTP(S) document");
    if (model_record->url != url)
        return Error::from_string_literal("Canonical source URL does not match its browser-owned tab record");
    if (request.host_generation == NumericLimits<u64>::max())
        return Error::from_string_literal("Hibernation source generation cannot advance safely");
    if (!request.hard_protections_are_clear())
        return Error::from_string_literal("Hibernation source has an active protection or is not a native safe GET");
    return {};
}

bool HibernationCoordinator::source_context_is_current(Operation const& operation) const
{
    if (!operation.request.view)
        return false;
    auto const& request = operation.request;
    auto& view = *request.view;
    if (&view.session() != &m_session || view.is_private() == IsPrivate::Yes || view.session_tab_id() != request.tab_id || !view.has_traversable()
        || !request.client || view.page().id() != request.page_id || &view.page().client() != request.client.ptr()
        || request.client->connection_incarnation() != operation.connection_incarnation || !request.client->is_open())
        return false;
    auto model_record = m_session.tab_model().tab(request.tab_id);
    if (!model_record || model_record->window_id != request.window_id || model_record->lifecycle != TabLifecycle::Live
        || model_record->generation != request.host_generation || model_record->keep_awake)
        return false;
    auto& traversable = view.traversable();
    auto root = traversable.find(request.traversable_id);
    if (traversable.id() != request.traversable_id || !root.has_value()
        || root->active_document().id() != request.document_id || !root->active_session_history_entry()
        || root->active_session_history_entry()->identity() != request.entry_identity)
        return false;
    return source_is_supported_for_hibernation(view) && request.hard_protections_are_clear && request.hard_protections_are_clear();
}

ErrorOr<u64> HibernationCoordinator::begin(Request request)
{
    RefPtr protector = this;
    if (m_operation.has_value() || m_wake_operation.has_value() || m_is_admitting || m_is_shutting_down)
        return Error::from_string_literal("A hibernation operation is already active for this session");
    m_is_admitting = true;
    ArmedScopeGuard clear_admitting = [&] { m_is_admitting = false; };
    TRY(validate_request(request));

    auto nonce = allocate_operation_nonce();
    ChildIdentity child { request.client->child_id(), request.client->pid() };
    auto& process_manager = Application::process_manager();
    auto pinned = process_manager.pinned_identity_for_child(child);
    if (!pinned.identity.has_value())
        return Error::from_string_literal("Hibernation renderer has no exact live ProcessManager identity");
    auto recovery_handle = TRY(HibernationProcessHandle::capture(child));
    if (recovery_handle.identity() != *pinned.identity)
        return Error::from_string_literal("Hibernation renderer identity changed during reservation");

    auto view = request.view;
    auto root = view->traversable().find(request.traversable_id);
    VERIFY(root.has_value());
    auto active_url = root->active_document_url();
    auto active_origin = root->active_document().origin();

    Optional<HibernationCandidateRecord> replacing_live_checkpoint_preimage;
    auto old_checkpoint_load = TRY(m_session.session_store->load_hibernation_candidate(request.tab_id));
    if (old_checkpoint_load.has_value()) {
        auto& old = old_checkpoint_load->candidate;
        if (old.phase != HibernationCandidatePhase::LiveCheckpoint
            || old.ticket.window_id != request.window_id || old.ticket.tab_id != request.tab_id
            || !old.wake_process.has_value() || *old.wake_process != *pinned.identity
            || !old.wake_page_id.has_value() || *old.wake_page_id != static_cast<i64>(request.page_id.value())
            || !old.wake_target_generation.has_value() || *old.wake_target_generation != request.host_generation
            || !old.wake_nonce.has_value() || *old.wake_nonce == 0)
            return Error::from_string_literal("Existing hibernation row is not the exact live checkpoint owned by this renderer");
        auto const& topology = old_checkpoint_load->current_window_topology;
        auto current_tab = topology.tabs.find_if([&](auto const& candidate) { return candidate.record.id == request.tab_id; });
        if (topology.window_id != request.window_id || current_tab == topology.tabs.end()
            || current_tab->record.lifecycle != TabLifecycle::Live || current_tab->record.generation != request.host_generation
            || current_tab->record.url != active_url)
            return Error::from_string_literal("Existing live checkpoint topology does not identify the exact current source tab");
        replacing_live_checkpoint_preimage = move(old);
    }

    auto process_ticket = TRY(process_manager.reserve_hibernation_operation(child, nonce));
    if (process_ticket.identity != recovery_handle.identity())
        return Error::from_string_literal("Hibernation operation ticket does not match its pinned child");

    auto connection_incarnation = request.client->connection_incarnation();
    m_operation = Operation {
        .request = move(request),
        .process_ticket = move(process_ticket),
        .recovery_handle = move(recovery_handle),
        .live_topology = {},
        .candidate_history = {},
        .candidate_storage = {},
        .replacing_live_checkpoint_preimage = move(replacing_live_checkpoint_preimage),
        .pending_topology = {},
        .prepared_viewport_state = {},
        .active_url = active_url,
        .active_origin = move(active_origin),
        .connection_incarnation = connection_incarnation,
        .timer = {},
        .phase = Operation::Phase::Preparing,
        .prepared_reply_received = false,
        .prepared_capture_succeeded = false,
        .window_fenced = false,
        .candidate_committed = false,
        .candidate_commit_uncertain = false,
        .registry_transition_started = false,
        .expected_exit_marked = false,
        .expected_exit_marking = false,
        .terminal_observed = false,
        .recovery_required = false,
        .store_release_finalized = false,
        .registry_release_committed = false,
        .completion_sent = false,
    };
    clear_admitting.disarm();
    m_is_admitting = false;
    arm_timer(nonce, prepare_timeout, [](HibernationCoordinator& coordinator, u64 operation_nonce) {
        if (coordinator.operation_is_current(operation_nonce))
            coordinator.begin_abort(operation_nonce, "Timed out waiting for the native renderer prepare reply or stop observation"sv);
    });

    auto weak_this = make_weak_ptr();
    auto prepare_result = m_operation->request.client->prepare_hibernation(
        m_operation->request.page_id, m_operation->request.window_id, m_operation->request.tab_id,
        m_operation->request.host_generation, nonce, m_operation->request.traversable_id,
        m_operation->request.document_id, m_operation->request.entry_identity,
        [weak_this, nonce](HibernationPrepareReply reply) mutable {
            if (weak_this)
                weak_this->did_receive_prepared(nonce, move(reply));
        },
        [weak_this, nonce] {
            if (weak_this)
                weak_this->did_receive_resume_ack(nonce);
        });
    if (prepare_result.is_error()) {
        // prepare_hibernation's error return is limited to preflight validation and occurs before it posts IPC. It is
        // not a transport-failure signal and cannot be treated as evidence that the child stopped or resumed.
        auto abandoned = process_manager.abandon_unsubmitted_hibernation_reservation(m_operation->process_ticket);
        if (abandoned.is_error()) {
            settle_recovery_required(nonce, "No prepare request was posted, but its exact ProcessManager reservation could not be retired"sv);
            return nonce;
        }
        finish_operation(nonce, Outcome::Refused, prepare_result.error().string_literal(), false);
    }
    return nonce;
}

ErrorOr<HibernationCoordinator::PreparedWake> HibernationCoordinator::begin_wake(SessionWindowId window_id, SessionTabId tab_id)
{
    RefPtr protector = this;
    if (m_is_shutting_down || m_is_admitting || m_operation.has_value() || m_wake_operation.has_value())
        return Error::from_string_literal("A hibernation or wake operation is already active for this session");
    if (m_session.is_private() == IsPrivate::Yes || !m_session.session_store || !m_session.session_store->is_persistent())
        return Error::from_string_literal("Wake requires the normal persistent browsing session");
    if (window_id <= 0 || tab_id <= 0)
        return Error::from_string_literal("Invalid logical tab identity for hibernation wake");

    m_is_admitting = true;
    ArmedScopeGuard clear_admitting = [&] { m_is_admitting = false; };
    auto& store = *m_session.session_store;
    auto loaded = TRY(store.load_hibernation_candidate(tab_id));
    if (!loaded.has_value())
        return Error::from_string_literal("No retained hibernation checkpoint exists for this tab");
    auto candidate = move(loaded->candidate);
    if (candidate.phase != HibernationCandidatePhase::Hibernated || candidate.ticket.window_id != window_id || candidate.ticket.tab_id != tab_id
        || candidate.ticket.target_generation == NumericLimits<u64>::max() || !candidate.history.has_value()
        || !candidate.history_current_used_step_index.has_value()
        || candidate.history->current_used_step_index != *candidate.history_current_used_step_index)
        return Error::from_string_literal("The retained checkpoint is not a stable, restorable hibernated tab");
    TRY(validate_snapshot_is_restorable(candidate.history->entries, candidate.history->used_steps, candidate.history->current_used_step_index));

    auto const* model_record = m_session.tab_model().tab(tab_id);
    if (!model_record || model_record->window_id != window_id || model_record->lifecycle != TabLifecycle::Hibernated
        || model_record->generation != candidate.ticket.target_generation)
        return Error::from_string_literal("The logical tab no longer matches its durable hibernation checkpoint");

    auto live_topology = TRY(TabModelSnapshot::capture(m_session.tab_model(), window_id));
    auto live_topology_bytes = TRY(live_topology.encode());
    auto persisted_topology_bytes = TRY(loaded->current_window_topology.encode());
    if (live_topology_bytes.bytes_as_string_view() != persisted_topology_bytes.bytes_as_string_view())
        return Error::from_string_literal("The in-memory hibernated window no longer matches its persisted topology");
    auto candidate_tab = loaded->current_window_topology.tabs.find_if([&](auto const& entry) { return entry.record.id == tab_id; });
    if (candidate_tab == loaded->current_window_topology.tabs.end() || candidate_tab->record.lifecycle != TabLifecycle::Hibernated
        || candidate_tab->record.generation != candidate.ticket.target_generation)
        return Error::from_string_literal("The persisted topology does not contain the exact hibernated tab generation");

    auto old_source = TRY(HibernationProcessHandle::probe(candidate.ticket.source_process));
    if (old_source.has_value() && !TRY(old_source->is_terminal()))
        return Error::from_string_literal("The exact former renderer is not yet terminal; wake is refused");

    auto registry_begin = TRY(m_session.tab_host_registry().begin_load(tab_id));
    if (registry_begin.outcome != TabHostBeginLoadResult::Outcome::Started || !registry_begin.ticket.has_value())
        return Error::from_string_literal("The hibernated tab already has a host or pending activation");
    auto activation_ticket = registry_begin.ticket.release_value();
    auto operation_nonce = allocate_operation_nonce();
    HibernationStorageContentIdentity content_identity {
        .revision = candidate.storage_revision,
        .digest = candidate.session_storage.digest,
    };
    m_wake_operation = WakeOperation {
        .operation_nonce = operation_nonce,
        .candidate = candidate.ticket,
        .content_identity = content_identity,
        .source_topology = loaded->current_window_topology,
        .pending_topology = {},
        .activation_ticket = activation_ticket,
        .wake_ticket = {},
        .history = candidate.history.release_value(),
        .page = {},
        .child = {},
        .process_handle = {},
        .process_bound = false,
        .process_terminal = false,
        .store_reset = false,
        .store_finalized = false,
        .registry_completed = false,
        .cleanup_in_progress = false,
        .recovery_required = false,
    };

    auto rollback_registry_without_claim = [&]() -> ErrorOr<void> {
        if (!m_wake_operation.has_value() || m_wake_operation->operation_nonce != operation_nonce)
            return Error::from_string_literal("Wake operation ownership was lost before durable claim");
        return m_session.tab_host_registry().rollback_hibernated_load({}, activation_ticket, candidate.ticket.target_generation);
    };
    auto retain_failed_wake = [&](Error const& cause) -> ErrorOr<PreparedWake> {
        (void)cause;
        m_wake_recovery_required = true;
        if (m_wake_operation.has_value())
            m_wake_operation->recovery_required = true;
        return Error::from_string_literal("Wake cleanup could not be proven complete; the coordinator retains the exact operation for recovery");
    };

    auto wake_nonce = operation_nonce;
    auto pending_topology = TabModelSnapshot::capture(m_session.tab_model(), window_id);
    if (pending_topology.is_error()) {
        auto rollback = rollback_registry_without_claim();
        if (rollback.is_error())
            return retain_failed_wake(rollback.error());
        m_wake_operation.clear();
        return pending_topology.release_error();
    }
    m_wake_operation->pending_topology = pending_topology.value();
    auto wake_ticket = store.begin_hibernation_wake(candidate.ticket, content_identity, wake_nonce, pending_topology.value());
    if (wake_ticket.is_error()) {
        // A failed SQLite commit can be ambiguous. Reload the exact row before rolling the in-memory reservation back.
        auto after_error = store.load_hibernation_candidate(tab_id);
        if (after_error.is_error())
            return retain_failed_wake(after_error.error());
        if (!after_error.value().has_value())
            return retain_failed_wake(wake_ticket.error());
        auto const& row = after_error.value()->candidate;
        if (row.phase == HibernationCandidatePhase::Hibernated && row.ticket == candidate.ticket) {
            auto row_topology = after_error.value()->current_window_topology.encode();
            auto source_topology = m_wake_operation->source_topology.encode();
            if (row_topology.is_error() || source_topology.is_error()
                || row_topology.value().bytes_as_string_view() != source_topology.value().bytes_as_string_view())
                return retain_failed_wake(wake_ticket.error());
            auto rollback = rollback_registry_without_claim();
            if (rollback.is_error())
                return retain_failed_wake(rollback.error());
            m_wake_operation.clear();
            return wake_ticket.release_error();
        }
        if (row.phase == HibernationCandidatePhase::PendingWake && row.ticket == candidate.ticket
            && row.wake_nonce == wake_nonce && row.wake_target_generation == candidate.ticket.target_generation + 1) {
            auto row_topology = after_error.value()->current_window_topology.encode();
            auto expected_topology = m_wake_operation->pending_topology->encode();
            if (row_topology.is_error() || expected_topology.is_error()
                || row_topology.value().bytes_as_string_view() != expected_topology.value().bytes_as_string_view())
                return retain_failed_wake(wake_ticket.error());
            m_wake_operation->wake_ticket = HibernationWakeTicket {
                .candidate = candidate.ticket,
                .wake_nonce = wake_nonce,
                .target_generation = candidate.ticket.target_generation + 1,
                .content_identity = content_identity,
            };
            m_wake_operation->cleanup_in_progress = true;
            auto cleanup = cleanup_uncommitted_wake_after_terminal(operation_nonce);
            if (cleanup.is_error())
                return retain_failed_wake(cleanup.error());
            return wake_ticket.release_error();
        }
        return retain_failed_wake(wake_ticket.error());
    }
    m_wake_operation->wake_ticket = wake_ticket.value();

    auto jar = StorageJar::create_from_session_storage_snapshot(candidate.session_storage);
    if (jar.is_error()) {
        m_wake_operation->cleanup_in_progress = true;
        auto cleanup = cleanup_uncommitted_wake_after_terminal(operation_nonce);
        if (cleanup.is_error())
            return retain_failed_wake(cleanup.error());
        return jar.release_error();
    }

    auto page = Application::the().open_page_for_new_tab(IsPrivate::No, jar.release_value());
    if (page.is_error()) {
        m_wake_operation->cleanup_in_progress = true;
        auto cleanup = cleanup_uncommitted_wake_after_terminal(operation_nonce);
        if (cleanup.is_error())
            return retain_failed_wake(cleanup.error());
        return page.release_error();
    }
    m_wake_operation->page = page.value();
    auto& client = page.value()->client();
    ChildIdentity child { client.child_id(), client.pid() };
    m_wake_operation->child = child;
    if (child.child_id == 0 || child.pid <= 0) {
        m_wake_operation->child = {};
        return retain_failed_wake(Error::from_string_literal("Fresh wake renderer identity is incomplete"));
    }
    size_t client_page_count = 0;
    bool exact_page_is_registered = false;
    client.for_each_page([&](WebContentPage& candidate_page) {
        ++client_page_count;
        exact_page_is_registered |= &candidate_page == page.value().ptr();
        return IterationDecision::Continue;
    });
    auto pinned = Application::process_manager().pinned_identity_for_child(child);
    if (!pinned.identity.has_value()) {
        return retain_failed_wake(Error::from_string_literal("Fresh wake renderer has no exact pinned ProcessManager identity"));
    }
    auto process_handle = HibernationProcessHandle::probe(*pinned.identity);
    if (process_handle.is_error()) {
        return retain_failed_wake(process_handle.error());
    }
    if (!process_handle.value().has_value()) {
        // The pinned pidfs identity was independently proven absent; this is the only pre-callback path that may
        // treat the exact replacement as terminal without a retained handle.
        m_wake_operation->process_terminal = true;
        m_wake_operation->cleanup_in_progress = true;
        auto cleanup = cleanup_uncommitted_wake_after_terminal(operation_nonce);
        if (cleanup.is_error())
            return retain_failed_wake(cleanup.error());
        return Error::from_string_literal("Fresh wake renderer disappeared before it could be bound");
    }
    m_wake_operation->process_handle = process_handle.release_value().release_value();
    auto is_terminal = m_wake_operation->process_handle->is_terminal();
    if (is_terminal.is_error()) {
        m_wake_operation->cleanup_in_progress = true;
        auto cleanup = cleanup_uncommitted_wake_after_terminal(operation_nonce);
        if (cleanup.is_error())
            return retain_failed_wake(cleanup.error());
        return is_terminal.release_error();
    }
    if (is_terminal.value()) {
        m_wake_operation->process_terminal = true;
        m_wake_operation->cleanup_in_progress = true;
        auto cleanup = cleanup_uncommitted_wake_after_terminal(operation_nonce);
        if (cleanup.is_error())
            return retain_failed_wake(cleanup.error());
        return Error::from_string_literal("Fresh wake renderer terminated before the durable wake claim could be bound");
    }

    if (!client.is_open() || !page.value()->is_open() || client_page_count != 1 || !exact_page_is_registered) {
        m_wake_operation->cleanup_in_progress = true;
        auto cleanup = cleanup_uncommitted_wake_after_terminal(operation_nonce);
        if (cleanup.is_error())
            return retain_failed_wake(cleanup.error());
        return Error::from_string_literal("Fresh wake page is not the exact sole page of its registered WebContent client");
    }

    auto page_id = static_cast<i64>(page.value()->id().value());
    auto bind_result = store.bind_hibernation_wake_process(wake_ticket.value(), *pinned.identity, page_id);
    if (bind_result.is_error()) {
        auto after_error = store.load_hibernation_candidate(tab_id);
        if (after_error.is_error())
            return retain_failed_wake(after_error.error());
        if (after_error.value().has_value()) {
            auto const& row = after_error.value()->candidate;
            m_wake_operation->process_bound = row.wake_process == *pinned.identity && row.wake_page_id == page_id;
        }
        m_wake_operation->cleanup_in_progress = true;
        auto cleanup = cleanup_uncommitted_wake_after_terminal(operation_nonce);
        if (cleanup.is_error())
            return retain_failed_wake(cleanup.error());
        return bind_result.release_error();
    }
    m_wake_operation->process_bound = true;

    PreparedWake prepared {
        .operation_nonce = operation_nonce,
        .candidate = candidate.ticket,
        .wake_ticket = wake_ticket.release_value(),
        .activation_ticket = activation_ticket,
        .page = page.release_value(),
        .history = m_wake_operation->history.value(),
    };
    clear_admitting.disarm();
    m_is_admitting = false;
    return prepared;
}

bool HibernationCoordinator::prepared_wake_matches(PreparedWake const& prepared) const
{
    if (!m_wake_operation.has_value())
        return false;
    auto const& operation = *m_wake_operation;
    return operation.operation_nonce == prepared.operation_nonce
        && operation.candidate == prepared.candidate
        && operation.wake_ticket.has_value() && *operation.wake_ticket == prepared.wake_ticket
        && operation.activation_ticket == prepared.activation_ticket
        && operation.page.ptr() == prepared.page.ptr();
}

ErrorOr<void> HibernationCoordinator::cleanup_uncommitted_wake_after_terminal(u64 operation_nonce)
{
    if (!m_wake_operation.has_value() || m_wake_operation->operation_nonce != operation_nonce)
        return Error::from_string_literal("No matching retained wake operation exists");
    auto& operation = *m_wake_operation;
    if (operation.store_finalized)
        return Error::from_string_literal("A finalized live checkpoint cannot be rolled back as a pending wake");
    operation.cleanup_in_progress = true;

    if (operation.process_handle.has_value() && !operation.process_terminal) {
        auto terminal = operation.process_handle->is_terminal();
        if (terminal.is_error() || !terminal.value()) {
            if (!operation.child.has_value()) {
                operation.recovery_required = true;
                m_wake_recovery_required = true;
                return Error::from_string_literal("Wake renderer identity has no exact registered child");
            }
            auto terminate = operation.process_handle->request_forceful_termination();
            if (terminate.is_error()) {
                operation.recovery_required = true;
                m_wake_recovery_required = true;
                return terminate.release_error();
            }
            auto waited = operation.process_handle->wait_until_terminal(5000);
            if (waited.is_error() || !waited.value()) {
                operation.recovery_required = true;
                m_wake_recovery_required = true;
                return Error::from_string_literal("Exact replacement renderer termination is not yet proven; wake recovery remains pending");
            }
        }
        operation.process_terminal = true;
    } else if (operation.child.has_value() && !operation.process_handle.has_value() && !operation.process_terminal) {
        operation.recovery_required = true;
        m_wake_recovery_required = true;
        return Error::from_string_literal("Wake child has no verified pidfd; retaining state until its exact ProcessManager exit is observed");
    } else if (!operation.child.has_value()) {
        // The old candidate source was already proven terminal before the wake claim began, and no replacement was created.
        operation.process_terminal = true;
    }

    auto& store = *m_session.session_store;
    if (!operation.wake_ticket.has_value()) {
        auto current = store.load_hibernation_candidate(operation.candidate.tab_id);
        if (current.is_error()) {
            operation.recovery_required = true;
            m_wake_recovery_required = true;
            return current.release_error();
        }
        if (!current.value().has_value()) {
            operation.recovery_required = true;
            m_wake_recovery_required = true;
            return Error::from_string_literal("Wake begin outcome cannot be reconciled because its candidate row is missing");
        }
        auto const& row = current.value()->candidate;
        if (row.ticket != operation.candidate) {
            operation.recovery_required = true;
            m_wake_recovery_required = true;
            return Error::from_string_literal("Wake begin outcome no longer matches its exact candidate ticket");
        }
        if (row.phase == HibernationCandidatePhase::Hibernated) {
            auto row_topology = current.value()->current_window_topology.encode();
            if (!operation.pending_topology.has_value()) {
                operation.recovery_required = true;
                m_wake_recovery_required = true;
                return Error::from_string_literal("Wake Loading topology is unavailable during stable-candidate cleanup");
            }
            auto expected_hibernated_topology = snapshot_with_lifecycle(*operation.pending_topology, operation.candidate.tab_id,
                TabLifecycle::Hibernated, operation.candidate.target_generation);
            if (expected_hibernated_topology.is_error()) {
                operation.recovery_required = true;
                m_wake_recovery_required = true;
                return expected_hibernated_topology.release_error();
            }
            auto expected_topology = expected_hibernated_topology.value().encode();
            if (row_topology.is_error() || expected_topology.is_error()
                || row_topology.value().bytes_as_string_view() != expected_topology.value().bytes_as_string_view()) {
                operation.recovery_required = true;
                m_wake_recovery_required = true;
                return Error::from_string_literal("Stable candidate topology does not match the exact in-memory Loading rollback preimage");
            }
            auto rollback = m_session.tab_host_registry().rollback_hibernated_load({}, operation.activation_ticket, operation.candidate.target_generation);
            if (rollback.is_error()) {
                operation.recovery_required = true;
                m_wake_recovery_required = true;
                return rollback.release_error();
            }
            m_wake_operation.clear();
            m_wake_recovery_required = false;
            return {};
        }
        if (row.phase != HibernationCandidatePhase::PendingWake || row.wake_nonce != operation.operation_nonce
            || row.wake_target_generation != operation.candidate.target_generation + 1 || !operation.pending_topology.has_value()) {
            operation.recovery_required = true;
            m_wake_recovery_required = true;
            return Error::from_string_literal("Wake begin outcome is neither the exact stable checkpoint nor its pending claim");
        }
        auto row_topology = current.value()->current_window_topology.encode();
        auto pending_topology = operation.pending_topology->encode();
        if (row_topology.is_error() || pending_topology.is_error()
            || row_topology.value().bytes_as_string_view() != pending_topology.value().bytes_as_string_view()) {
            operation.recovery_required = true;
            m_wake_recovery_required = true;
            return Error::from_string_literal("Pending wake topology changed while reconciling the wake begin outcome");
        }
        operation.wake_ticket = HibernationWakeTicket {
            .candidate = operation.candidate,
            .wake_nonce = operation.operation_nonce,
            .target_generation = operation.candidate.target_generation + 1,
            .content_identity = operation.content_identity,
        };
    }

    if (!operation.store_reset) {
        auto reset = store.abort_hibernation_wake_after_terminal(*operation.wake_ticket);
        if (reset.is_error()) {
            operation.recovery_required = true;
            m_wake_recovery_required = true;
            return reset.release_error();
        }
        operation.store_reset = true;
    }
    auto rollback = m_session.tab_host_registry().rollback_hibernated_load({}, operation.activation_ticket, operation.candidate.target_generation);
    if (rollback.is_error()) {
        // Durable state is now Hibernated again; keep the coordinator operation/fence visible so the exact in-memory
        // Loading reservation can be repaired without navigating or claiming that the wake succeeded.
        operation.recovery_required = true;
        m_wake_recovery_required = true;
        return rollback.release_error();
    }
    m_wake_operation.clear();
    m_wake_recovery_required = false;
    return {};
}

ErrorOr<void> HibernationCoordinator::abort_wake(PreparedWake const& prepared)
{
    if (!prepared_wake_matches(prepared))
        return Error::from_string_literal("Stale or foreign prepared wake handle");
    if (m_wake_operation->store_finalized) {
        m_wake_operation->recovery_required = true;
        m_wake_recovery_required = true;
        return Error::from_string_literal("The live checkpoint was finalized; wake rollback is no longer safe");
    }
    m_wake_operation->cleanup_in_progress = true;
    return cleanup_uncommitted_wake_after_terminal(prepared.operation_nonce);
}

ErrorOr<void> HibernationCoordinator::finalize_wake(PreparedWake const& prepared, ViewImplementation const& view, NonnullOwnPtr<TabHost> host)
{
    if (!prepared_wake_matches(prepared))
        return Error::from_string_literal("Stale or foreign prepared wake handle");
    auto& operation = *m_wake_operation;
    if (operation.recovery_required || operation.process_terminal || operation.store_finalized || !operation.process_bound
        || !operation.process_handle.has_value() || !operation.child.has_value() || !operation.page || !operation.history.has_value())
        return Error::from_string_literal("Prepared wake is no longer in a finalizable state");
    if (&view.session() != &m_session || view.is_private() == IsPrivate::Yes || view.session_tab_id() != operation.candidate.tab_id
        || !view.has_traversable() || &view.page() != operation.page.ptr() || &view.page().client() != &operation.page->client()
        || view.traversable().id() != operation.page->traversable().id() || host->view_implementation() != &view
        || !operation.page->is_open() || !operation.page->client().is_open() || !operation.page->displays_tab())
        return Error::from_string_literal("Final wake view does not match the exact new native page");

    auto const* model_record = m_session.tab_model().tab(operation.candidate.tab_id);
    if (!model_record || model_record->window_id != operation.candidate.window_id || model_record->lifecycle != TabLifecycle::Loading
        || model_record->generation != operation.activation_ticket.generation
        || operation.activation_ticket.tab_id != operation.candidate.tab_id || operation.activation_ticket.window_id != operation.candidate.window_id)
        return Error::from_string_literal("Wake activation ticket no longer matches its exact Loading tab");
    auto pinned = Application::process_manager().pinned_identity_for_child(*operation.child);
    if (!pinned.identity.has_value() || *pinned.identity != operation.process_handle->identity())
        return Error::from_string_literal("Wake renderer is no longer the exact pinned ProcessManager child");

    auto final_topology = TabModelSnapshot::capture(m_session.tab_model(), operation.candidate.window_id);
    if (final_topology.is_error())
        return final_topology.release_error();
    auto live_snapshot = snapshot_with_lifecycle(final_topology.value(), operation.candidate.tab_id, TabLifecycle::Live, operation.activation_ticket.generation);
    if (live_snapshot.is_error())
        return live_snapshot.release_error();
    auto page_id = static_cast<i64>(operation.page->id().value());
    auto& store = *m_session.session_store;
    auto finalized = store.finalize_hibernation_wake(*operation.wake_ticket, operation.process_handle->identity(), page_id, live_snapshot.value());
    if (finalized.is_error()) {
        auto reloaded = store.load_hibernation_candidate(operation.candidate.tab_id);
        if (reloaded.is_error()) {
            operation.recovery_required = true;
            m_wake_recovery_required = true;
            return reloaded.release_error();
        }
        if (!reloaded.value().has_value()) {
            operation.recovery_required = true;
            m_wake_recovery_required = true;
            return finalized.release_error();
        }
        auto const& row = reloaded.value()->candidate;
        auto row_topology = reloaded.value()->current_window_topology.encode();
        auto encoded_expected_history = encode_hibernation_history(*operation.history);
        if (row_topology.is_error() || encoded_expected_history.is_error()) {
            operation.recovery_required = true;
            m_wake_recovery_required = true;
            return finalized.release_error();
        }

        auto matches_history = [&](SessionHistorySnapshot const& history) {
            auto encoded = encode_hibernation_history(history);
            return !encoded.is_error() && encoded.value() == encoded_expected_history.value();
        };

        // A failed transaction can leave the exact PendingWake row untouched. That proves the final CAS did not
        // commit, so the caller may run abort_wake and reset it. Storage clears are allowed during the wake and
        // therefore the latest payload/revision are deliberately not compared to the pre-wake copy here.
        auto expected_pending_topology = operation.pending_topology.has_value()
            ? operation.pending_topology->encode()
            : ErrorOr<String> { Error::from_string_literal("Pending wake topology is unavailable") };
        if (row.ticket == operation.candidate && row.phase == HibernationCandidatePhase::PendingWake
            && row.wake_nonce == operation.wake_ticket->wake_nonce
            && row.wake_target_generation == operation.wake_ticket->target_generation
            && row.wake_process == operation.process_handle->identity() && row.wake_page_id == page_id
            && row.history.has_value() && row.history_current_used_step_index == operation.history->current_used_step_index
            && matches_history(*row.history) && !expected_pending_topology.is_error()
            && row_topology.value().bytes_as_string_view() == expected_pending_topology.value().bytes_as_string_view())
            return finalized.release_error();

        // The complementary proof is an exact committed LiveCheckpoint. Compare the complete history encoding,
        // including document state, serialized script/history state, navigation IDs, scroll and directives.
        auto expected_live_topology = live_snapshot.value().encode();
        if (row.ticket != operation.candidate || row.phase != HibernationCandidatePhase::LiveCheckpoint
            || row.wake_process != operation.process_handle->identity() || row.wake_page_id != page_id
            || row.wake_nonce != operation.wake_ticket->wake_nonce || row.wake_target_generation != operation.wake_ticket->target_generation
            || row.storage_revision != operation.content_identity.revision || row.session_storage.digest != operation.content_identity.digest
            || !row.history.has_value() || row.history_current_used_step_index != operation.history->current_used_step_index
            || !matches_history(*row.history) || expected_live_topology.is_error()
            || row_topology.value().bytes_as_string_view() != expected_live_topology.value().bytes_as_string_view()) {
            operation.recovery_required = true;
            m_wake_recovery_required = true;
            return finalized.release_error();
        }
    }
    operation.store_finalized = true;

    // The store must publish the exact LiveCheckpoint before the registry exposes a Live host. If this fails after
    // the durable commit, keep the checkpoint and Loading record for explicit recovery; never navigate author code.
    auto completed = m_session.tab_host_registry().complete(operation.activation_ticket, move(host));
    if (completed.is_error()) {
        operation.recovery_required = true;
        m_wake_recovery_required = true;
        return completed.release_error();
    }
    operation.registry_completed = true;

    // The coordinator is the only issuer of this one-shot history-population lease. It is armed only after both the
    // durable LiveCheckpoint and the exact Loading->Live registry transition succeeded.
    auto target_entry = current_history_entry(*operation.history);
    if (!target_entry.has_value() || !target_entry->url.scheme().is_one_of("http"sv, "https"sv)) {
        operation.recovery_required = true;
        m_wake_recovery_required = true;
        return Error::from_string_literal("Committed wake history has no supported current network entry");
    }
    auto encoded_identity = m_session.identity_service().encoded_document_identity_for_view(view.view_id(), target_entry->url);
    if (encoded_identity.is_error()) {
        operation.recovery_required = true;
        m_wake_recovery_required = true;
        return encoded_identity.release_error();
    }
    auto identity_snapshot = Web::Identity::DocumentIdentityCodec::decode(encoded_identity.value());
    auto site_compatibility = Web::SiteCompatibilityData::from_json(Application::the().site_compatibility_data());
    if (identity_snapshot.is_error() || site_compatibility.is_error()) {
        operation.recovery_required = true;
        m_wake_recovery_required = true;
        return Error::from_string_literal("Unable to resolve identity for the exact wake history request");
    }
    auto identity = adopt_ref(*new Web::Identity::SharedDocumentIdentity(identity_snapshot.release_value()));
    auto compatibility = adopt_ref(*new Web::SharedSiteCompatibilityData(site_compatibility.release_value()));
    auto const& settings = Application::settings();
    Web::LoaderConfig loader_config {
        .user_agent = Application::the().user_agent_string(),
        .site_compatibility = move(compatibility),
        .preferred_languages = settings.languages(),
        .enable_global_privacy_control = settings.global_privacy_control() == GlobalPrivacyControl::Yes,
    };
    auto request_data = Web::Loader::create_browser_navigation_request(target_entry->url, loader_config, identity.ptr());
    if (request_data.is_error()) {
        operation.recovery_required = true;
        m_wake_recovery_required = true;
        return request_data.release_error();
    }
    auto owner = BrowserOwnedNavigation::create(m_session, request_data.release_value());
    if (owner.is_error()) {
        operation.recovery_required = true;
        m_wake_recovery_required = true;
        return owner.release_error();
    }
    auto navigation_id = Utf16String::from_utf8(AK::generate_random_uuid());
    Web::HTML::BrowserOwnedHistoryNavigationContext history_context {
        .navigation_id = move(navigation_id),
        .document_identity = encoded_identity.release_value(),
        .browser_owned_get_network_seam = true,
    };
    auto armed = view.traversable().arm_wake_history_restore({}, prepared.operation_nonce, *operation.history, move(history_context), owner.release_value());
    if (armed.is_error()) {
        operation.recovery_required = true;
        m_wake_recovery_required = true;
        return armed.release_error();
    }
    m_wake_operation.clear();
    m_wake_recovery_required = false;
    return {};
}

bool HibernationCoordinator::operation_is_current(u64 nonce) const
{
    return m_operation.has_value() && m_operation->process_ticket.nonce == nonce;
}

Optional<u64> HibernationCoordinator::active_operation_nonce() const
{
    if (!m_operation.has_value())
        return {};
    return m_operation->process_ticket.nonce;
}

void HibernationCoordinator::arm_timer(u64 nonce, AK::Duration duration, Function<void(HibernationCoordinator&, u64)> callback)
{
    if (!operation_is_current(nonce))
        return;
    auto weak_this = make_weak_ptr();
    m_operation->timer = Core::Timer::create_single_shot(duration, [weak_this, nonce, callback = move(callback)]() mutable {
        auto protector = weak_this.strong_ref();
        if (protector && protector->operation_is_current(nonce))
            callback(*protector, nonce);
    });
    m_operation->timer->start();
}

void HibernationCoordinator::did_receive_prepared(u64 nonce, HibernationPrepareReply reply)
{
    RefPtr protector = this;
    if (!operation_is_current(nonce) || m_operation->phase != Operation::Phase::Preparing || m_operation->prepared_reply_received)
        return;
    m_operation->prepared_reply_received = true;
    m_operation->prepared_capture_succeeded = reply.captured;
    if (!reply.captured) {
        begin_abort(nonce, "Renderer explicitly refused the bounded hibernation capture"sv);
        return;
    }

    auto proofs = validate_prepare_proofs(reply, m_operation->request, m_operation->active_url, m_operation->active_origin, nonce);
    if (proofs.is_error()) {
        begin_abort(nonce, proofs.error().string_literal());
        return;
    }

    if (!source_context_is_current(*m_operation)) {
        begin_abort(nonce, "Hibernation source changed before its exact prepared reply"sv);
        return;
    }
    auto prepared_entry_state = move(reply.viewport_state.value());
    // The operation's exact history entry is the only viewport state the initial root-only path may update.
    if (prepared_entry_state.entry_identity != m_operation->request.entry_identity) {
        begin_abort(nonce, "Prepared viewport state did not match the admitted history entry"sv);
        return;
    }
    m_operation->prepared_viewport_state = move(prepared_entry_state);
    advance_if_stopped(nonce);
}

void HibernationCoordinator::did_receive_resume_ack(u64 nonce)
{
    RefPtr protector = this;
    if (!operation_is_current(nonce))
        return;
    auto& process_manager = Application::process_manager();
    auto acknowledged = process_manager.acknowledge_hibernation_resume(m_operation->process_ticket);
    if (acknowledged.is_error()) {
        begin_abort_cleanup_deadline(nonce);
        return;
    }
    if (auto phase = process_manager.hibernation_operation_phase(m_operation->process_ticket); phase == HibernationOperationPhase::AbortResumed)
        settle_precommit_abort(nonce, Outcome::Aborted, "Hibernation aborted and exact renderer resumption was acknowledged"sv);
}

void HibernationCoordinator::process_state_observed(ProcessManager::ProcessStateObservation const& observation)
{
    if (m_is_shutting_down)
        return;
    if (!m_operation.has_value() || observation.child.child_id != m_operation->process_ticket.child.child_id
        || observation.child.pid != m_operation->process_ticket.child.pid)
        return;
    RefPtr protector = this;
    auto nonce = m_operation->process_ticket.nonce;
    auto phase = Application::process_manager().hibernation_operation_phase(m_operation->process_ticket);
    if (!phase.has_value())
        return;
    if (*phase == HibernationOperationPhase::Stopped && m_operation->phase == Operation::Phase::Preparing)
        advance_if_stopped(nonce);
    else if (*phase == HibernationOperationPhase::AbortResumed && m_operation->phase == Operation::Phase::Aborting)
        settle_precommit_abort(nonce, Outcome::Aborted, "Hibernation abort completed with an exact continued child and native acknowledgement"sv);
    else if (*phase == HibernationOperationPhase::Terminal) {
        m_operation->terminal_observed = true;
        if (m_operation->candidate_committed)
            finalize_after_terminal(nonce);
        else if (m_operation->candidate_commit_uncertain)
            settle_commit_outcome_uncertain(nonce, "Renderer terminated while the durable candidate outcome remains uncertain"sv);
        else
            settle_recovery_required(nonce, "Renderer terminated before durable candidate commit; the retained live checkpoint requires recovery"sv);
    } else if (*phase == HibernationOperationPhase::Unverifiable && m_operation->phase != Operation::Phase::CommittedPendingRelease) {
        begin_abort_cleanup_deadline(nonce);
    }
}

void HibernationCoordinator::process_exited(ChildIdentity child, Optional<int>)
{
    if (m_is_shutting_down)
        return;
    if (m_wake_operation.has_value() && m_wake_operation->child.has_value()
        && child.child_id == m_wake_operation->child->child_id && child.pid == m_wake_operation->child->pid) {
        m_wake_operation->process_terminal = true;
        if (!m_wake_operation->store_finalized) {
            m_wake_operation->cleanup_in_progress = true;
            auto nonce = m_wake_operation->operation_nonce;
            auto cleanup = cleanup_uncommitted_wake_after_terminal(nonce);
            if (cleanup.is_error()) {
                m_wake_operation->recovery_required = true;
                m_wake_recovery_required = true;
                dbgln("Unable to roll back exact terminal wake child: {}", cleanup.error());
            }
        } else {
            m_wake_operation->recovery_required = true;
            m_wake_recovery_required = true;
        }
        return;
    }
    if (!m_operation.has_value() || child.child_id != m_operation->process_ticket.child.child_id || child.pid != m_operation->process_ticket.child.pid)
        return;
    auto phase = Application::process_manager().hibernation_operation_phase(m_operation->process_ticket);
    if (!phase.has_value() || *phase != HibernationOperationPhase::Terminal)
        return;
    RefPtr protector = this;
    auto nonce = m_operation->process_ticket.nonce;
    m_operation->terminal_observed = true;
    if (m_operation->candidate_committed)
        finalize_after_terminal(nonce);
    else if (m_operation->candidate_commit_uncertain)
        settle_commit_outcome_uncertain(nonce, "Renderer terminated while the durable candidate outcome remains uncertain"sv);
    else
        settle_recovery_required(nonce, "Exact renderer terminated before durable candidate commit; recovery is required"sv);
}

void HibernationCoordinator::process_observation_lost(ChildIdentity child, int)
{
    if (m_is_shutting_down)
        return;
    if (m_wake_operation.has_value() && m_wake_operation->child.has_value()
        && child.child_id == m_wake_operation->child->child_id && child.pid == m_wake_operation->child->pid) {
        m_wake_operation->recovery_required = true;
        m_wake_recovery_required = true;
        return;
    }
    if (!m_operation.has_value() || child.child_id != m_operation->process_ticket.child.child_id || child.pid != m_operation->process_ticket.child.pid)
        return;
    RefPtr protector = this;
    auto nonce = m_operation->process_ticket.nonce;
    if (m_operation->candidate_committed) {
        settle_committed_pending(nonce, "Process observation was lost after durable candidate commit; retained for recovery"sv);
        return;
    }
    if (m_operation->candidate_commit_uncertain) {
        settle_commit_outcome_uncertain(nonce, "Process observation was lost while the candidate commit outcome remains uncertain"sv);
        return;
    }
    begin_abort_cleanup_deadline(nonce);
}

void HibernationCoordinator::advance_if_stopped(u64 nonce)
{
    RefPtr protector = this;
    if (!operation_is_current(nonce) || m_operation->phase != Operation::Phase::Preparing
        || !m_operation->prepared_reply_received || !m_operation->prepared_capture_succeeded)
        return;
    if (Application::process_manager().hibernation_operation_phase(m_operation->process_ticket) != HibernationOperationPhase::Stopped)
        return;
    if (!source_context_is_current(*m_operation)) {
        begin_abort(nonce, "Hibernation source or hard-protection state changed before commit"sv);
        return;
    }

    // A failed flush may have fenced before detecting the failure. Record the attempt first so every abort path
    // releases the caller-owned fence.
    m_operation->window_fenced = true;
    auto fence_result = m_operation->request.fence_and_flush_live_window_topology();
    if (!operation_is_current(nonce))
        return;
    if (fence_result.is_error()) {
        begin_abort(nonce, fence_result.error().string_literal());
        return;
    }
    if (!source_context_is_current(*m_operation)) {
        begin_abort(nonce, "Hibernation source changed while fencing its window"sv);
        return;
    }

    auto live_topology = TabModelSnapshot::capture(m_session.tab_model(), m_operation->request.window_id);
    if (live_topology.is_error()) {
        begin_abort(nonce, live_topology.error().string_literal());
        return;
    }
    auto live_tab = live_topology.value().tabs.find_if([&](auto const& candidate) { return candidate.record.id == m_operation->request.tab_id; });
    if (live_tab == live_topology.value().tabs.end() || live_tab->record.lifecycle != TabLifecycle::Live
        || live_tab->record.generation != m_operation->request.host_generation || live_tab->record.window_id != m_operation->request.window_id) {
        begin_abort(nonce, "Flushed source topology does not match the live tab generation"sv);
        return;
    }
    m_operation->live_topology = live_topology.release_value();

    auto checkpoint_load = m_session.session_store->load_hibernation_candidate(m_operation->request.tab_id);
    if (checkpoint_load.is_error()) {
        begin_abort(nonce, checkpoint_load.error().string_literal());
        return;
    }
    if (m_operation->replacing_live_checkpoint_preimage.has_value()) {
        if (!checkpoint_load.value().has_value()) {
            begin_abort(nonce, "Existing live checkpoint disappeared before replacement"sv);
            return;
        }
        auto checkpoint_validation = validate_live_checkpoint_preimage(*m_operation, checkpoint_load.value().value());
        if (checkpoint_validation.is_error()) {
            begin_abort(nonce, checkpoint_validation.error().string_literal());
            return;
        }
    } else if (checkpoint_load.value().has_value()) {
        begin_abort(nonce, "A hibernation row appeared after admission and cannot be replaced"sv);
        return;
    }

    auto* model_record = m_session.tab_model().tab(m_operation->request.tab_id);
    if (!model_record || model_record->generation != m_operation->request.host_generation) {
        begin_abort(nonce, "Tab host registry refused the source hibernation transition"sv);
        return;
    }
    auto begin_registry_transition = m_session.tab_host_registry().begin_hibernate(m_operation->request.tab_id, m_operation->request.host_generation);
    if (begin_registry_transition.is_error()) {
        begin_abort(nonce, begin_registry_transition.error().string_literal());
        return;
    }
    m_operation->registry_transition_started = true;

    auto view = m_operation->request.view;
    if (!view || !view->has_traversable()) {
        begin_abort(nonce, "Source view disappeared after the renderer stopped"sv);
        return;
    }
    auto history = view->session_history_snapshot();
    auto scroll_result = update_captured_root_scroll(history, *m_operation->prepared_viewport_state, m_operation->request.entry_identity);
    if (scroll_result.is_error()) {
        begin_abort(nonce, scroll_result.error().string_literal());
        return;
    }
    auto current_entry = current_history_entry(history);
    if (!current_entry.has_value() || current_entry->url != m_operation->active_url
        || Web::HTML::session_history_entry_identity(*current_entry) != m_operation->request.entry_identity) {
        begin_abort(nonce, "Canonical current history entry changed during hibernation capture"sv);
        return;
    }
    auto storage = view->traversable().session_storage().snapshot_session_storage();
    if (storage.is_error()) {
        begin_abort(nonce, storage.error().string_literal());
        return;
    }
    m_operation->candidate_history = move(history);
    m_operation->candidate_storage = storage.release_value();

    auto pending_topology = make_pending_topology(*m_operation);
    if (pending_topology.is_error()) {
        begin_abort(nonce, pending_topology.error().string_literal());
        return;
    }
    m_operation->pending_topology = pending_topology.release_value();
    auto const& ticket = m_operation->process_ticket;
    HibernationCandidateTicket candidate_ticket {
        .window_id = m_operation->request.window_id,
        .tab_id = m_operation->request.tab_id,
        .source_generation = m_operation->request.host_generation,
        .target_generation = m_operation->request.host_generation + 1,
        .operation_nonce = nonce,
        .source_process = ticket.identity,
        .source_page_id = static_cast<i64>(m_operation->request.page_id.value()),
    };
    Optional<HibernationCandidateTicket> replacing_ticket;
    if (m_operation->replacing_live_checkpoint_preimage.has_value())
        replacing_ticket = m_operation->replacing_live_checkpoint_preimage->ticket;
    auto stored = m_session.session_store->commit_hibernation_candidate(
        { .tab_id = candidate_ticket.tab_id, .history = m_operation->candidate_history, .url = m_operation->active_url }, candidate_ticket,
        *m_operation->pending_topology, *m_operation->candidate_history, *m_operation->candidate_storage, replacing_ticket);
    if (stored.is_error()) {
        bool committed = false;
        auto proof = prove_candidate_outcome(*m_operation, committed);
        if (proof.is_error()) {
            m_operation->candidate_commit_uncertain = true;
            settle_commit_outcome_uncertain(nonce, "Candidate transaction outcome is unreadable while the exact renderer remains stopped"sv);
            return;
        }
        if (!committed) {
            begin_abort(nonce, stored.error().string_literal());
            return;
        }
    }
    m_operation->candidate_committed = true;
    m_operation->phase = Operation::Phase::CommittedPendingRelease;
    if (m_operation->timer)
        m_operation->timer->stop();
    continue_committed_release(nonce);
}

ErrorOr<TabModelSnapshot> HibernationCoordinator::make_pending_topology(Operation const& operation)
{
    auto snapshot = TabModelSnapshot::capture(m_session.tab_model(), operation.request.window_id);
    if (snapshot.is_error())
        return snapshot.release_error();
    auto tab = snapshot.value().tabs.find_if([&](auto const& candidate) { return candidate.record.id == operation.request.tab_id; });
    if (tab == snapshot.value().tabs.end() || tab->record.lifecycle != TabLifecycle::Hibernating || tab->record.generation != operation.request.host_generation)
        return Error::from_string_literal("Pending topology lost the exact hibernating source generation");
    return snapshot.release_value();
}

ErrorOr<TabModelSnapshot> HibernationCoordinator::make_final_topology(Operation const& operation) const
{
    if (!operation.pending_topology.has_value())
        return Error::from_string_literal("Committed candidate has no exact pending topology");
    return snapshot_with_lifecycle(*operation.pending_topology, operation.request.tab_id, TabLifecycle::Hibernated, operation.request.host_generation + 1);
}

ErrorOr<void> HibernationCoordinator::prove_candidate_outcome(Operation const& operation, bool& candidate_is_committed) const
{
    candidate_is_committed = false;
    auto loaded = TRY(m_session.session_store->load_hibernation_candidate(operation.request.tab_id));
    if (loaded.has_value()) {
        auto const& candidate = loaded->candidate;
        if (operation.replacing_live_checkpoint_preimage.has_value()
            && matches_live_checkpoint_preimage(candidate, *operation.replacing_live_checkpoint_preimage)) {
            auto expected_live = TRY(operation.live_topology.encode());
            auto actual_live = TRY(loaded->current_window_topology.encode());
            if (expected_live.bytes_as_string_view() != actual_live.bytes_as_string_view())
                return Error::from_string_literal("Original live checkpoint remains, but its window topology differs from the exact pre-commit snapshot");
            return {};
        }
        if (candidate.ticket.operation_nonce != operation.process_ticket.nonce || candidate.ticket.window_id != operation.request.window_id
            || candidate.ticket.tab_id != operation.request.tab_id || candidate.ticket.source_generation != operation.request.host_generation
            || candidate.ticket.target_generation != operation.request.host_generation + 1
            || candidate.ticket.source_page_id != static_cast<i64>(operation.request.page_id.value())
            || candidate.ticket.source_process != operation.process_ticket.identity || candidate.phase != HibernationCandidatePhase::AwaitingRelease)
            return Error::from_string_literal("An unrelated or malformed hibernation candidate occupies the source tab");
        if (!operation.candidate_storage.has_value() || candidate.session_storage.digest != operation.candidate_storage->digest
            || candidate.session_storage.payload.bytes() != operation.candidate_storage->payload.bytes())
            return Error::from_string_literal("Stored hibernation candidate differs from the stopped source snapshot");
        if (!operation.pending_topology.has_value())
            return Error::from_string_literal("Pending topology is unavailable while proving candidate commit");
        auto expected = TRY(operation.pending_topology->encode());
        auto actual = TRY(loaded->current_window_topology.encode());
        if (expected.bytes_as_string_view() != actual.bytes_as_string_view())
            return Error::from_string_literal("Stored candidate topology differs from the stopped source topology");
        candidate_is_committed = true;
        return {};
    }

    if (operation.replacing_live_checkpoint_preimage.has_value())
        return Error::from_string_literal("Prior live checkpoint disappeared while proving the replacement transaction");

    auto persisted = TRY(m_session.session_store->load_tab_model_snapshot(operation.request.window_id));
    if (!persisted.has_value())
        return Error::from_string_literal("Persisted source topology is missing while proving transaction rollback");
    auto expected_live = TRY(operation.live_topology.encode());
    if (persisted->bytes_as_string_view() != expected_live.bytes_as_string_view())
        return Error::from_string_literal("Persisted topology is neither the exact live preimage nor the candidate commit");
    return {};
}

ErrorOr<void> HibernationCoordinator::validate_live_checkpoint_preimage(Operation const& operation, HibernationCandidateLoad const& loaded) const
{
    if (!operation.replacing_live_checkpoint_preimage.has_value()
        || !matches_live_checkpoint_preimage(loaded.candidate, *operation.replacing_live_checkpoint_preimage))
        return Error::from_string_literal("Existing live checkpoint changed during renderer preparation");
    auto expected_topology = TRY(operation.live_topology.encode());
    auto actual_topology = TRY(loaded.current_window_topology.encode());
    if (expected_topology.bytes_as_string_view() != actual_topology.bytes_as_string_view())
        return Error::from_string_literal("Existing live checkpoint topology changed during renderer preparation");
    return {};
}

void HibernationCoordinator::begin_abort(u64 nonce, StringView reason)
{
    if (!operation_is_current(nonce) || m_operation->candidate_committed || m_operation->candidate_commit_uncertain || m_operation->recovery_required)
        return;
    m_operation->phase = Operation::Phase::Aborting;
    if (m_operation->timer)
        m_operation->timer->stop();

    auto& process_manager = Application::process_manager();
    auto phase = process_manager.hibernation_operation_phase(m_operation->process_ticket);
    if (phase == HibernationOperationPhase::AbortResumed) {
        settle_precommit_abort(nonce, Outcome::Aborted, reason);
        return;
    }
    if (phase == HibernationOperationPhase::Terminal) {
        m_operation->terminal_observed = true;
        settle_recovery_required(nonce, "Exact renderer terminated before the hibernation abort could resume it"sv);
        return;
    }
    if (phase != HibernationOperationPhase::AbortPending) {
        auto abort = process_manager.request_hibernation_abort(m_operation->process_ticket);
        if (abort.is_error()) {
            auto kill = m_operation->recovery_handle.request_forceful_termination();
            if (kill.is_error())
                dbgln("Unable to request exact-child cleanup after hibernation abort failure: {}", kill.error());
        }
    }
    begin_abort_cleanup_deadline(nonce);
}

void HibernationCoordinator::begin_abort_cleanup_deadline(u64 nonce)
{
    arm_timer(nonce, abort_timeout, [](HibernationCoordinator& coordinator, u64 operation_nonce) {
        coordinator.force_cleanup_after_abort_deadline(operation_nonce);
    });
}

void HibernationCoordinator::force_cleanup_after_abort_deadline(u64 nonce)
{
    if (!operation_is_current(nonce) || m_operation->candidate_committed)
        return;
    auto phase = Application::process_manager().hibernation_operation_phase(m_operation->process_ticket);
    if (phase == HibernationOperationPhase::Terminal) {
        m_operation->terminal_observed = true;
        settle_recovery_required(nonce, "Exact renderer terminated before candidate commit during abort cleanup"sv);
        return;
    }
    if (phase == HibernationOperationPhase::AbortResumed) {
        settle_precommit_abort(nonce, Outcome::Aborted, "Exact renderer completed abort/resume cleanup"sv);
        return;
    }
    auto termination = m_operation->recovery_handle.request_forceful_termination();
    if (termination.is_error())
        dbgln("Unable to terminate exact renderer after hibernation abort deadline: {}", termination.error());
    arm_timer(nonce, terminal_cleanup_timeout, [](HibernationCoordinator& coordinator, u64 operation_nonce) {
        if (!coordinator.operation_is_current(operation_nonce))
            return;
        auto phase = Application::process_manager().hibernation_operation_phase(coordinator.m_operation->process_ticket);
        if (phase == HibernationOperationPhase::Terminal) {
            coordinator.m_operation->terminal_observed = true;
            coordinator.settle_recovery_required(operation_nonce, "Exact renderer terminated before candidate commit during abort cleanup"sv);
        } else {
            coordinator.settle_recovery_required(operation_nonce, "Exact renderer cleanup is not terminally observable; admission remains fenced"sv);
        }
    });
}

ErrorOr<void> HibernationCoordinator::cancel(u64 nonce)
{
    if (!operation_is_current(nonce))
        return Error::from_string_literal("Hibernation operation nonce is stale");
    if (m_operation->candidate_committed || m_operation->candidate_commit_uncertain || m_operation->recovery_required)
        return Error::from_string_literal("A committed or recovery-required hibernation operation cannot be canceled or resumed");
    begin_abort(nonce, "Hibernation was canceled before durable candidate commit"sv);
    return {};
}

void HibernationCoordinator::settle_precommit_abort(u64 nonce, Outcome outcome, StringView message)
{
    RefPtr protector = this;
    if (!operation_is_current(nonce) || m_operation->candidate_committed)
        return;
    if (Application::process_manager().hibernation_operation_phase(m_operation->process_ticket) != HibernationOperationPhase::AbortResumed)
        return;
    auto& operation = *m_operation;
    if (operation.timer)
        operation.timer->stop();
    if (operation.registry_transition_started) {
        auto const* tab = m_session.tab_model().tab(operation.request.tab_id);
        if (!tab || tab->lifecycle != TabLifecycle::Hibernating || tab->generation != operation.request.host_generation) {
            settle_recovery_required(nonce, "Exact renderer resumed but its hibernating host-registry state cannot be restored safely"sv);
            return;
        }
        auto registry_abort = m_session.tab_host_registry().abort_hibernate(operation.request.tab_id, operation.request.host_generation);
        if (registry_abort.is_error()) {
            settle_recovery_required(nonce, "Exact renderer resumed but TabHostRegistry could not restore the live host"sv);
            return;
        }
    }
    auto process_rearm = Application::process_manager().rearm_hibernation_after_abort(operation.process_ticket);
    if (process_rearm.is_error()) {
        settle_recovery_required(nonce, "Abort resumed the exact child, but ProcessManager could not rearm the exact operation"sv);
        return;
    }
    auto client_rearm = operation.request.client->rearm_hibernation_prepare_after_abort(nonce);
    if (client_rearm.is_error()) {
        settle_recovery_required(nonce, "Abort resumed the exact child, but its WebContent prepare latch could not be rearmed"sv);
        return;
    }
    finish_operation(nonce, outcome, message, true);
}

void HibernationCoordinator::continue_committed_release(u64 nonce)
{
    RefPtr protector = this;
    if (!operation_is_current(nonce) || !m_operation->candidate_committed)
        return;
    auto& operation = *m_operation;
    auto& process_manager = Application::process_manager();
    auto process_phase = process_manager.hibernation_operation_phase(operation.process_ticket);
    if (process_phase == HibernationOperationPhase::Terminal) {
        operation.terminal_observed = true;
        finalize_after_terminal(nonce);
        return;
    }
    if (process_phase != HibernationOperationPhase::Committed) {
        auto committed = process_manager.commit_hibernation_operation(operation.process_ticket);
        if (committed.is_error()) {
            settle_committed_pending(nonce, "Candidate is durable but ProcessManager did not commit exact child release"sv);
            return;
        }
    }
    if (!operation.expected_exit_marked) {
        if (operation.expected_exit_marking)
            return;
        operation.expected_exit_marking = true;
        auto expected = operation.request.mark_expected_source_death(HibernationCandidateTicket {
            .window_id = operation.request.window_id,
            .tab_id = operation.request.tab_id,
            .source_generation = operation.request.host_generation,
            .target_generation = operation.request.host_generation + 1,
            .operation_nonce = nonce,
            .source_process = operation.process_ticket.identity,
            .source_page_id = static_cast<i64>(operation.request.page_id.value()),
        });
        if (!operation_is_current(nonce))
            return;
        m_operation->expected_exit_marking = false;
        if (expected.is_error()) {
            settle_committed_pending(nonce, "Candidate is durable but expected-source-death routing could not be installed"sv);
            return;
        }
        operation.expected_exit_marked = true;
    }
    if (!operation.terminal_observed) {
        auto terminate = process_manager.terminate_committed_hibernation_child(operation.process_ticket);
        if (terminate.is_error()) {
            // Do not use the pidfd fallback after commit; ProcessManager remains the sole release authority.
            settle_committed_pending(nonce, "Candidate is durable but exact ProcessManager termination did not proceed"sv);
            return;
        }
        arm_timer(nonce, terminal_cleanup_timeout, [](HibernationCoordinator& coordinator, u64 operation_nonce) {
            if (coordinator.operation_is_current(operation_nonce)
                && Application::process_manager().hibernation_operation_phase(coordinator.m_operation->process_ticket) != HibernationOperationPhase::Terminal)
                coordinator.settle_committed_pending(operation_nonce, "Committed source termination remains unobserved; candidate retained for recovery"sv);
        });
        return;
    }
    finalize_after_terminal(nonce);
}

void HibernationCoordinator::finalize_after_terminal(u64 nonce)
{
    RefPtr protector = this;
    if (!operation_is_current(nonce) || !m_operation->candidate_committed || !m_operation->terminal_observed)
        return;
    auto& operation = *m_operation;
    if (operation.timer)
        operation.timer->stop();
    HibernationCandidateTicket candidate_ticket {
        .window_id = operation.request.window_id,
        .tab_id = operation.request.tab_id,
        .source_generation = operation.request.host_generation,
        .target_generation = operation.request.host_generation + 1,
        .operation_nonce = nonce,
        .source_process = operation.process_ticket.identity,
        .source_page_id = static_cast<i64>(operation.request.page_id.value()),
    };
    if (!operation.store_release_finalized) {
        auto final_topology = make_final_topology(operation);
        if (final_topology.is_error()) {
            settle_committed_pending(nonce, "Source is terminal but final hibernated topology could not be constructed"sv);
            return;
        }
        auto finalized = m_session.session_store->finalize_hibernation_release(candidate_ticket, final_topology.value());
        if (finalized.is_error()) {
            settle_committed_pending(nonce, "Source is terminal but durable hibernation finalization failed; candidate retained"sv);
            return;
        }
        operation.store_release_finalized = true;
    }
    if (!operation.registry_release_committed) {
        auto registry_commit = m_session.tab_host_registry().commit_hibernate(operation.request.tab_id, operation.request.host_generation);
        if (registry_commit.is_error()) {
            settle_committed_pending(nonce, "Hibernation was finalized but the host registry could not release its terminal host"sv);
            return;
        }
        operation.registry_release_committed = true;
    }
    auto manager_finish = Application::process_manager().finish_hibernation_operation(operation.process_ticket);
    if (manager_finish.is_error()) {
        settle_committed_pending(nonce, "Hibernation is durable and the renderer terminal, but its process ticket could not be retired"sv);
        return;
    }
    finish_operation(nonce, Outcome::Hibernated, "Tab hibernated after durable candidate commit and exact renderer termination"sv, true);
}

void HibernationCoordinator::settle_committed_pending(u64 nonce, StringView message)
{
    RefPtr protector = this;
    if (!operation_is_current(nonce))
        return;
    if (m_operation->timer)
        m_operation->timer->stop();
    auto callback = move(m_operation->request.on_complete);
    m_operation->phase = Operation::Phase::CommittedPendingRelease;
    m_operation->completion_sent = true;
    Result result { Outcome::CommittedPendingRecovery, MUST(String::from_utf8(message)) };
    if (callback)
        callback(move(result));
}

void HibernationCoordinator::settle_commit_outcome_uncertain(u64 nonce, StringView message)
{
    RefPtr protector = this;
    if (!operation_is_current(nonce) || !m_operation->candidate_commit_uncertain || m_operation->candidate_committed)
        return;
    if (m_operation->timer)
        m_operation->timer->stop();
    auto callback = move(m_operation->request.on_complete);
    m_operation->phase = Operation::Phase::CommittedPendingRelease;
    m_operation->completion_sent = true;
    Result result { Outcome::CommitOutcomeUncertain, MUST(String::from_utf8(message)) };
    if (callback)
        callback(move(result));
}

void HibernationCoordinator::settle_recovery_required(u64 nonce, StringView message)
{
    RefPtr protector = this;
    if (!operation_is_current(nonce))
        return;
    auto phase = Application::process_manager().hibernation_operation_phase(m_operation->process_ticket);
    if (phase == HibernationOperationPhase::Terminal || phase == HibernationOperationPhase::AbortResumed) {
        auto retired = Application::process_manager().finish_hibernation_operation(m_operation->process_ticket);
        if (retired.is_error())
            dbgln("Unable to retire terminal precommit hibernation ticket: {}", retired.error());
    }
    if (m_operation->timer)
        m_operation->timer->stop();
    auto callback = move(m_operation->request.on_complete);
    m_operation->phase = Operation::Phase::CommittedPendingRelease;
    m_operation->recovery_required = true;
    m_operation->completion_sent = true;
    Result result { Outcome::RecoveryRequired, MUST(String::from_utf8(message)) };
    if (callback)
        callback(move(result));
}

ErrorOr<void> HibernationCoordinator::retry_committed_release(u64 nonce)
{
    if (operation_is_current(nonce) && m_operation->recovery_required)
        return Error::from_string_literal("This hibernation operation is retained for explicit recovery");
    if (!operation_is_current(nonce) || (!m_operation->candidate_committed && !m_operation->candidate_commit_uncertain))
        return Error::from_string_literal("No matching committed hibernation release is awaiting recovery");
    if (m_operation->candidate_commit_uncertain) {
        bool candidate_is_committed = false;
        auto proof = prove_candidate_outcome(*m_operation, candidate_is_committed);
        if (proof.is_error())
            return proof.release_error();
        if (!candidate_is_committed) {
            m_operation->candidate_commit_uncertain = false;
            begin_abort(nonce, "Replacement candidate is absent and persisted live checkpoint/topology still match the exact pre-commit state"sv);
            return {};
        }
        m_operation->candidate_commit_uncertain = false;
        m_operation->candidate_committed = true;
    }
    continue_committed_release(nonce);
    return {};
}

void HibernationCoordinator::finish_operation(u64 nonce, Outcome outcome, StringView message, bool release_fence)
{
    RefPtr protector = this;
    if (!operation_is_current(nonce))
        return;
    auto operation = m_operation.release_value();
    if (operation.timer)
        operation.timer->stop();
    if (operation.request.client)
        operation.request.client->retire_hibernation_prepare(nonce);
    auto callback = move(operation.request.on_complete);
    if (release_fence && operation.window_fenced)
        operation.request.release_live_window_fence();
    Result result { outcome, MUST(String::from_utf8(message)) };
    if (callback)
        callback(move(result));
}

void HibernationCoordinator::shutdown()
{
    m_is_shutting_down = true;
    if (m_operation.has_value()) {
        auto nonce = m_operation->process_ticket.nonce;
        m_operation->request.on_complete = {};
        if (m_operation->request.client)
            m_operation->request.client->retire_hibernation_prepare(nonce);
        m_operation->request.client = nullptr;
        if (m_operation->timer)
            m_operation->timer->stop();
        // Shutdown is an exact-child cleanup request, not release proof. Do not resume the renderer, invoke UI/death
        // hooks, or finalize the candidate here: their owners may already be tearing down. Any committed candidate is
        // intentionally left durable and unfinished for startup recovery.
        auto result = m_operation->recovery_handle.request_forceful_termination();
        if (result.is_error())
            dbgln("Unable to terminate exact WebContent child during hibernation coordinator shutdown: {}", result.error());
    }
    if (m_wake_operation.has_value()) {
        auto& wake = *m_wake_operation;
        if (wake.process_handle.has_value()) {
            auto result = wake.process_handle->request_forceful_termination();
            if (result.is_error())
                dbgln("Unable to terminate exact wake WebContent child during coordinator shutdown: {}", result.error());
        } else if (wake.child.has_value()) {
            auto result = Application::process_manager().terminate_child(wake.child->child_id, Core::Process::TerminationMode::Forceful);
            if (result.is_error())
                dbgln("Unable to request exact wake child termination during coordinator shutdown: {}", result.error());
        }
        // No shutdown path claims terminal or performs Store/registry rollback. The durable pending/live checkpoint
        // remains for startup recovery, and dropping the page/client refs avoids callbacks into a tearing-down App.
        m_wake_recovery_required = true;
        m_wake_operation.clear();
    }
}

}
