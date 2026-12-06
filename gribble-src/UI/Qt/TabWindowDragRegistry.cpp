/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Random.h>
#include <UI/Qt/TabWindowDragRegistry.h>

#include <QObject>

namespace Ladybird {

TabWindowDragRegistry::TabWindowDragRegistry(u64 ticket_lifetime_ms, size_t maximum_pending_tickets)
    : m_ticket_lifetime_ms(ticket_lifetime_ms)
    , m_maximum_pending_tickets(maximum_pending_tickets)
{
    VERIFY(m_ticket_lifetime_ms > 0);
    VERIFY(m_maximum_pending_tickets > 0);
    m_clock.start();
}

TabWindowDragRegistry& TabWindowDragRegistry::the()
{
    static TabWindowDragRegistry registry;
    return registry;
}

void TabWindowDragRegistry::prune_dead_owners()
{
    m_entries.remove_all_matching([&](auto const& entry) {
        auto now = static_cast<u64>(m_clock.elapsed());
        return entry.owner.isNull() || (now >= entry.created_at_ms && now - entry.created_at_ms >= m_ticket_lifetime_ms);
    });
}

ErrorOr<TabWindowDragRegistry::Ticket> TabWindowDragRegistry::begin(QObject& source_owner, u64 session_id, WebView::SessionWindowId source_window, WebView::ModelItemId source_item, Vector<WebView::SessionTabId> selected_tabs)
{
    if (session_id == 0 || source_window == 0 || source_item.value <= 0
        || (source_item.kind != WebView::ModelItemId::Kind::Tab && source_item.kind != WebView::ModelItemId::Kind::Stack))
        return Error::from_string_literal("Invalid source identity for tab drag");

    prune_dead_owners();
    if (m_entries.size() >= m_maximum_pending_tickets)
        return Error::from_string_literal("Too many active tab drag operations");

    auto nonce = generate_random_uuid();
    for (auto const& entry : m_entries) {
        if (entry.nonce == nonce)
            return Error::from_string_literal("Unable to issue a unique tab drag ticket");
    }

    m_entries.append({
        .nonce = nonce,
        .owner = &source_owner,
        .session_id = session_id,
        .window_id = source_window,
        .item = source_item,
        .selected_tabs = move(selected_tabs),
        .created_at_ms = static_cast<u64>(m_clock.elapsed()),
    });
    return Ticket { .nonce = move(nonce) };
}

Optional<TabWindowDragRegistry::Source> TabWindowDragRegistry::inspect(Ticket const& ticket, u64 target_session_id, SourceValidator validator)
{
    prune_dead_owners();
    if (ticket.nonce.is_empty() || ticket.nonce.bytes().size() > 64)
        return {};
    Optional<size_t> index;
    for (size_t i = 0; i < m_entries.size(); ++i) {
        if (m_entries[i].nonce == ticket.nonce) {
            index = i;
            break;
        }
    }
    if (!index.has_value())
        return {};

    auto entry = m_entries[index.value()];
    if (entry.owner.isNull() || entry.session_id != target_session_id || !validator)
        return {};
    if (!validator(*entry.owner, entry.window_id, entry.item) || entry.owner.isNull())
        return {};
    for (auto id : entry.selected_tabs) {
        if (!validator(*entry.owner, entry.window_id, WebView::ModelItemId::tab(id)) || entry.owner.isNull())
            return {};
    }

    return Source {
        .owner = entry.owner,
        .session_id = entry.session_id,
        .window_id = entry.window_id,
        .item = entry.item,
        .selected_tabs = move(entry.selected_tabs),
    };
}

Optional<TabWindowDragRegistry::Source> TabWindowDragRegistry::consume(Ticket const& ticket, u64 target_session_id, SourceValidator validator)
{
    prune_dead_owners();
    if (ticket.nonce.is_empty() || ticket.nonce.bytes().size() > 64)
        return {};
    Optional<size_t> index;
    for (size_t i = 0; i < m_entries.size(); ++i) {
        if (m_entries[i].nonce == ticket.nonce) {
            index = i;
            break;
        }
    }
    if (!index.has_value())
        return {};

    // Consume before invoking caller validation: model callbacks can reenter UI code,
    // and a ticket must never authorize a second drop even if validation fails.
    auto entry = m_entries.take(index.value());
    if (entry.owner.isNull() || entry.session_id != target_session_id || !validator)
        return {};
    if (!validator(*entry.owner, entry.window_id, entry.item) || entry.owner.isNull())
        return {};
    for (auto id : entry.selected_tabs) {
        if (!validator(*entry.owner, entry.window_id, WebView::ModelItemId::tab(id)) || entry.owner.isNull())
            return {};
    }

    return Source {
        .owner = entry.owner,
        .session_id = entry.session_id,
        .window_id = entry.window_id,
        .item = entry.item,
        .selected_tabs = move(entry.selected_tabs),
    };
}

void TabWindowDragRegistry::cancel(Ticket const& ticket)
{
    m_entries.remove_all_matching([&](auto const& entry) { return entry.nonce == ticket.nonce; });
}

size_t TabWindowDragRegistry::pending_count()
{
    prune_dead_owners();
    return m_entries.size();
}

}
