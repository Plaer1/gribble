/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibWebView/TabHostRegistry.h>

namespace WebView {

TabHostRegistry::TabHostRegistry(TabModel& model)
    : m_model(model)
    , m_origin(adopt_ref(*new TabHostRegistryOrigin))
{
}

TabHostRegistry::~TabHostRegistry()
{
    m_is_destroying = true;
    m_pending_loads.clear();
    while (!m_hosts.is_empty()) {
        auto id = m_hosts.begin()->key;
        auto host = m_hosts.take(id);
        host.clear();
    }
}

bool TabHostRegistry::owns_ticket(TabHostActivationTicket const& ticket) const
{
    return ticket.m_origin.ptr() == m_origin.ptr();
}

bool TabHostRegistry::is_current_pending(TabHostActivationTicket const& ticket) const
{
    if (!owns_ticket(ticket))
        return false;
    auto it = m_pending_loads.find(ticket.tab_id);
    return it != m_pending_loads.end() && it->value == ticket;
}

void TabHostRegistry::release_stale_host(SessionTabId id)
{
    bool is_stale = false;
    {
        auto it = m_hosts.find(id);
        if (it == m_hosts.end())
            return;
        auto const* record = m_model.tab(id);
        is_stale = !record || record->generation != it->value.generation || (record->lifecycle != TabLifecycle::Live && record->lifecycle != TabLifecycle::Hibernating);
    }
    if (!is_stale)
        return;
    auto stale_host = m_hosts.take(id);
}

ErrorOr<TabHostBeginLoadResult> TabHostRegistry::begin_load(SessionTabId id)
{
    if (m_is_destroying)
        return Error::from_string_literal("Tab host registry is being destroyed");
    release_stale_host(id);
    if (auto host_it = m_hosts.find(id); host_it != m_hosts.end()) {
        auto const* record = m_model.tab(id);
        if (record && record->lifecycle == TabLifecycle::Hibernating)
            return Error::from_string_literal("Tab host is being hibernated");
        if (record && host_it->value.window_id != record->window_id)
            return Error::from_string_literal("Live host must be explicitly rebound after a window move");
        return TabHostBeginLoadResult { .outcome = TabHostBeginLoadResult::Outcome::ExistingHost };
    }

    auto const* record = m_model.tab(id);
    if (!record)
        return Error::from_string_literal("Cannot reserve a host for an unknown tab");
    if (auto pending = m_pending_loads.find(id); pending != m_pending_loads.end()) {
        auto const& ticket = pending->value;
        if (owns_ticket(ticket) && record->window_id == ticket.window_id && record->generation == ticket.generation && record->lifecycle == TabLifecycle::Loading)
            return TabHostBeginLoadResult { .outcome = TabHostBeginLoadResult::Outcome::AlreadyPending, .ticket = ticket };
        auto stale_ticket = m_pending_loads.take(id);
    }
    if (record->lifecycle != TabLifecycle::Dormant && record->lifecycle != TabLifecycle::Hibernated && record->lifecycle != TabLifecycle::Failed)
        return Error::from_string_literal("Tab is not in a host-creatable lifecycle state");
    if (record->generation == NumericLimits<u64>::max() || m_next_serial == NumericLimits<u64>::max())
        return Error::from_string_literal("Tab host activation ticket counter exhausted");

    auto window_id = record->window_id;
    auto next_generation = record->generation + 1;
    auto serial = m_next_serial++;
    TabHostActivationTicket ticket { id, window_id, next_generation, serial, m_origin };

    // Install the ticket before changing lifecycle: TabModel observers are synchronous and may reenter this registry.
    m_pending_loads.set(id, ticket);
    auto transition = m_model.update_lifecycle(id, TabLifecycle::Loading, next_generation - 1, next_generation);
    if (transition.is_error()) {
        auto current = m_pending_loads.find(id);
        if (current != m_pending_loads.end() && current->value == ticket)
            m_pending_loads.remove(id);
        return transition.release_error();
    }

    if (is_current_pending(ticket))
        return TabHostBeginLoadResult { .outcome = TabHostBeginLoadResult::Outcome::Started, .ticket = ticket };
    if (auto* current = m_model.tab(id); current && current->window_id == window_id && current->generation == next_generation && current->lifecycle == TabLifecycle::Live && m_hosts.contains(id))
        return TabHostBeginLoadResult { .outcome = TabHostBeginLoadResult::Outcome::ExistingHost };
    return Error::from_string_literal("Host reservation was invalidated during a model change callback");
}

ErrorOr<void> TabHostRegistry::complete(TabHostActivationTicket const& ticket, NonnullOwnPtr<TabHost> host)
{
    if (m_is_destroying)
        return Error::from_string_literal("Tab host registry is being destroyed");
    if (!is_current_pending(ticket))
        return Error::from_string_literal("Stale or foreign tab host completion");
    auto const* record = m_model.tab(ticket.tab_id);
    if (!record || record->window_id != ticket.window_id || record->generation != ticket.generation || record->lifecycle != TabLifecycle::Loading) {
        auto stale_ticket = m_pending_loads.take(ticket.tab_id);
        return Error::from_string_literal("Tab host completion no longer matches the model record");
    }

    // Publish the host before the synchronous lifecycle notification, without retaining map iterators across it.
    m_pending_loads.remove(ticket.tab_id);
    m_hosts.set(ticket.tab_id, HostEntry { .window_id = ticket.window_id, .generation = ticket.generation, .host = move(host) });
    auto transition = m_model.update_lifecycle(ticket.tab_id, TabLifecycle::Live, ticket.generation, ticket.generation);
    if (transition.is_error()) {
        auto rejected_host = m_hosts.take(ticket.tab_id);
        return transition.release_error();
    }

    release_stale_host(ticket.tab_id);
    if (!m_hosts.contains(ticket.tab_id))
        return Error::from_string_literal("Tab host was invalidated during a model change callback");
    return {};
}

ErrorOr<void> TabHostRegistry::fail(TabHostActivationTicket const& ticket)
{
    if (m_is_destroying)
        return Error::from_string_literal("Tab host registry is being destroyed");
    if (!is_current_pending(ticket))
        return Error::from_string_literal("Stale or foreign tab host failure");
    auto const* record = m_model.tab(ticket.tab_id);
    if (!record || record->window_id != ticket.window_id || record->generation != ticket.generation || record->lifecycle != TabLifecycle::Loading) {
        auto stale_ticket = m_pending_loads.take(ticket.tab_id);
        return Error::from_string_literal("Tab host failure no longer matches the model record");
    }

    m_pending_loads.remove(ticket.tab_id);
    return m_model.update_lifecycle(ticket.tab_id, TabLifecycle::Failed, ticket.generation, ticket.generation);
}

ErrorOr<void> TabHostRegistry::rollback_hibernated_load(Badge<HibernationCoordinator>, TabHostActivationTicket const& ticket, u64 hibernated_generation)
{
    if (m_is_destroying)
        return Error::from_string_literal("Tab host registry is being destroyed");
    if (!is_current_pending(ticket) || m_hosts.contains(ticket.tab_id) || hibernated_generation == NumericLimits<u64>::max() || ticket.generation != hibernated_generation + 1)
        return Error::from_string_literal("Cannot roll back a stale or hosted hibernated-tab activation");
    auto const* record = m_model.tab(ticket.tab_id);
    if (!record || record->window_id != ticket.window_id || record->generation != ticket.generation || record->lifecycle != TabLifecycle::Loading)
        return Error::from_string_literal("Hibernated-tab activation no longer matches its Loading record");

    // Remove the exact reservation before the synchronous model observer runs. The special model primitive is
    // inaccessible to ordinary callers and restores only this unpublished Loading generation.
    m_pending_loads.remove(ticket.tab_id);
    auto rollback = m_model.rollback_hibernated_load({}, ticket.tab_id, ticket.generation, hibernated_generation);
    if (rollback.is_error()) {
        record = m_model.tab(ticket.tab_id);
        if (record && record->window_id == ticket.window_id && record->generation == ticket.generation && record->lifecycle == TabLifecycle::Loading && !m_pending_loads.contains(ticket.tab_id))
            m_pending_loads.set(ticket.tab_id, ticket);
        return rollback.release_error();
    }
    return {};
}

ErrorOr<void> TabHostRegistry::rebind_to_current_window(SessionTabId id, u64 expected_generation)
{
    if (m_is_destroying)
        return Error::from_string_literal("Tab host registry is being destroyed");
    auto host_it = m_hosts.find(id);
    auto const* record = m_model.tab(id);
    if (host_it == m_hosts.end() || !record || record->generation != expected_generation || record->lifecycle != TabLifecycle::Live || host_it->value.generation != expected_generation)
        return Error::from_string_literal("Cannot rebind a missing or stale live host");
    host_it->value.window_id = record->window_id;
    return {};
}

ErrorOr<void> TabHostRegistry::begin_hibernate(SessionTabId id, u64 expected_generation)
{
    if (m_is_destroying)
        return Error::from_string_literal("Tab host registry is being destroyed");
    if (m_pending_loads.contains(id))
        return Error::from_string_literal("Cannot hibernate a tab while its host is loading");
    auto host_it = m_hosts.find(id);
    auto const* record = m_model.tab(id);
    if (!record || host_it == m_hosts.end())
        return Error::from_string_literal("Cannot hibernate a tab without a live host");
    if (record->lifecycle != TabLifecycle::Live || record->generation != expected_generation || host_it->value.generation != expected_generation || host_it->value.window_id != record->window_id)
        return Error::from_string_literal("Cannot hibernate a stale or non-live tab host");
    return m_model.update_lifecycle(id, TabLifecycle::Hibernating, expected_generation, expected_generation);
}

ErrorOr<void> TabHostRegistry::abort_hibernate(SessionTabId id, u64 expected_generation)
{
    if (m_is_destroying)
        return Error::from_string_literal("Tab host registry is being destroyed");
    auto const* record = m_model.tab(id);
    if (!record || record->lifecycle != TabLifecycle::Hibernating || record->generation != expected_generation || !m_hosts.contains(id))
        return Error::from_string_literal("No matching hibernation is in progress");
    return m_model.update_lifecycle(id, TabLifecycle::Live, expected_generation, expected_generation);
}

ErrorOr<void> TabHostRegistry::commit_hibernate(SessionTabId id, u64 expected_generation)
{
    if (m_is_destroying)
        return Error::from_string_literal("Tab host registry is being destroyed");
    if (expected_generation == NumericLimits<u64>::max())
        return Error::from_string_literal("Cannot hibernate after generation counter exhaustion");
    {
        auto const* record = m_model.tab(id);
        auto host_it = m_hosts.find(id);
        if (!record || record->lifecycle != TabLifecycle::Hibernating || record->generation != expected_generation || host_it == m_hosts.end() || host_it->value.generation != expected_generation)
            return Error::from_string_literal("No matching hibernation is in progress");
    }

    // Remove the slot before publishing Hibernated so synchronous observers see a consistent registry, then release
    // the host only after the model accepted the transition. Host destruction may reenter; the slot is already gone.
    auto entry = m_hosts.take(id).release_value();
    auto transition = m_model.update_lifecycle(id, TabLifecycle::Hibernated, expected_generation, expected_generation + 1);
    if (transition.is_error()) {
        m_hosts.set(id, move(entry));
        return transition.release_error();
    }
    auto released_host = move(entry.host);
    return {};
}

ErrorOr<void> TabHostRegistry::invalidate(SessionTabId id)
{
    if (m_is_destroying)
        return Error::from_string_literal("Tab host registry is being destroyed");
    auto const* record = m_model.tab(id);
    Optional<TabLifecycle> invalidated_lifecycle;
    u64 generation = 0;
    if (record) {
        if (record->generation == NumericLimits<u64>::max())
            return Error::from_string_literal("Cannot invalidate tab host after generation counter exhaustion");

        generation = record->generation;
        if (record->lifecycle == TabLifecycle::Loading)
            invalidated_lifecycle = TabLifecycle::Dormant;
        else if (record->lifecycle == TabLifecycle::Live)
            invalidated_lifecycle = TabLifecycle::Failed;
        else if (record->lifecycle == TabLifecycle::Dormant || record->lifecycle == TabLifecycle::Hibernated || record->lifecycle == TabLifecycle::Failed)
            invalidated_lifecycle = record->lifecycle;
        else
            return Error::from_string_literal("Cannot invalidate host during another lifecycle transition");
    }

    bool record_exists = record != nullptr;
    record = nullptr;
    auto pending = m_pending_loads.take(id);
    auto owned_host = m_hosts.take(id);
    if (!record_exists)
        return {};

    // Destruction can reenter the registry. The map entries are already absent; do not keep a model pointer across it.
    pending.clear();
    owned_host.clear();

    record = m_model.tab(id);
    if (!record || record->generation != generation)
        return Error::from_string_literal("Tab changed while its host was being invalidated");
    return m_model.update_lifecycle(id, invalidated_lifecycle.value(), generation, generation + 1);
}

ErrorOr<void> TabHostRegistry::reconcile(TabModelDelta const& delta)
{
    if (m_is_destroying)
        return Error::from_string_literal("Tab host registry is being destroyed");
    Vector<SessionTabId> removed_ids;
    for (auto item : delta.removed) {
        if (item.kind == ModelItemId::Kind::Tab)
            removed_ids.append(item.value);
    }
    for (auto id : removed_ids) {
        auto pending = m_pending_loads.take(id);
        auto host = m_hosts.take(id);
    }

    Vector<SessionTabId> moved_ids;
    HashMap<SessionTabId, bool> seen_moved;
    for (auto item : delta.moved) {
        Vector<ModelItemId> pending { item };
        while (!pending.is_empty()) {
            auto moved = pending.take_last();
            if (moved.kind == ModelItemId::Kind::Tab) {
                if (!seen_moved.contains(moved.value)) {
                    seen_moved.set(moved.value, true);
                    moved_ids.append(moved.value);
                }
                continue;
            }
            auto const* stack = m_model.stack({ moved.value });
            if (!stack)
                continue;
            for (auto child : m_model.children(stack->window_id, stack->id))
                pending.append(child);
        }
    }
    for (auto id : moved_ids) {
        // Reparenting/reordering inside one window does not invalidate a pending load: its ticket
        // is bound to the stable tab ID, window ID and generation, none of which changed. A real
        // window transfer still cancels the request. Keep live hosts owned until the frontend
        // reparents them and explicitly calls rebind_to_current_window().
        auto const* record = m_model.tab(id);
        auto pending = m_pending_loads.find(id);
        if (pending == m_pending_loads.end())
            continue;

        auto const& ticket = pending->value;
        if (record && owns_ticket(ticket) && record->window_id == ticket.window_id && record->generation == ticket.generation && record->lifecycle == TabLifecycle::Loading)
            continue;

        if (record && record->lifecycle == TabLifecycle::Loading && record->generation == NumericLimits<u64>::max())
            return Error::from_string_literal("Cannot cancel moved load after generation counter exhaustion");
        m_pending_loads.remove(id);
        if (record && record->lifecycle == TabLifecycle::Loading) {
            auto generation = record->generation;
            TRY(m_model.update_lifecycle(id, TabLifecycle::Dormant, generation, generation + 1));
        }
    }

    Vector<SessionTabId> ids_to_check;
    HashMap<SessionTabId, bool> seen_updated;
    for (auto item : delta.updated) {
        if (item.kind == ModelItemId::Kind::Tab && !seen_updated.contains(item.value)) {
            seen_updated.set(item.value, true);
            ids_to_check.append(item.value);
        }
    }
    for (auto id : ids_to_check) {
        bool pending_is_stale = false;
        {
            auto const* record = m_model.tab(id);
            auto pending = m_pending_loads.find(id);
            pending_is_stale = pending != m_pending_loads.end() && (!record || record->window_id != pending->value.window_id || record->generation != pending->value.generation || record->lifecycle != TabLifecycle::Loading);
        }
        if (pending_is_stale) {
            auto stale_ticket = m_pending_loads.take(id);
        }
        release_stale_host(id);
    }
    return {};
}

TabHost* TabHostRegistry::host(SessionTabId id)
{
    if (m_is_destroying)
        return nullptr;
    release_stale_host(id);
    auto it = m_hosts.find(id);
    if (it == m_hosts.end())
        return nullptr;
    auto const* record = m_model.tab(id);
    if (!record || record->window_id != it->value.window_id)
        return nullptr;
    return it->value.host.ptr();
}

bool TabHostRegistry::has_pending_load(SessionTabId id) const
{
    return !m_is_destroying && m_pending_loads.contains(id);
}

}
