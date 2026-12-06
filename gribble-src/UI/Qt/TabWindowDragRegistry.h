/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Function.h>
#include <AK/Optional.h>
#include <AK/String.h>
#include <AK/Vector.h>
#include <LibWebView/TabModel.h>

#include <QElapsedTimer>
#include <QPointer>

class QObject;

namespace Ladybird {

// Browser-process provenance for a future native cross-window tab drag. The UUID
// may be carried in QMimeData, but it is only a lookup key: the registry retains
// source identity and a guarded owner locally, and every drop must revalidate the
// source against its live model before it can be acted on. The eventual drop caller
// must also validate the target owner/window, exact session and privacy mode; this
// registry does not establish target-window membership or authorize a transfer.
class TabWindowDragRegistry {
public:
    struct Ticket {
        String nonce;
    };

    struct Source {
        QPointer<QObject> owner;
        u64 session_id { 0 };
        WebView::SessionWindowId window_id { 0 };
        WebView::ModelItemId item {};
        Vector<WebView::SessionTabId> selected_tabs;
    };

    using SourceValidator = Function<bool(QObject&, WebView::SessionWindowId, WebView::ModelItemId)>;

    explicit TabWindowDragRegistry(u64 ticket_lifetime_ms = 5 * 60 * 1000, size_t maximum_pending_tickets = 128);
    static TabWindowDragRegistry& the();

    ErrorOr<Ticket> begin(QObject& source_owner, u64 session_id, WebView::SessionWindowId source_window, WebView::ModelItemId source_item, Vector<WebView::SessionTabId> selected_tabs = {});
    Optional<Source> inspect(Ticket const&, u64 target_session_id, SourceValidator);
    Optional<Source> consume(Ticket const&, u64 target_session_id, SourceValidator);
    void cancel(Ticket const&);
    size_t pending_count();

private:
    struct Entry {
        String nonce;
        QPointer<QObject> owner;
        u64 session_id { 0 };
        WebView::SessionWindowId window_id { 0 };
        WebView::ModelItemId item {};
        Vector<WebView::SessionTabId> selected_tabs;
        u64 created_at_ms { 0 };
    };

    void prune_dead_owners();
    Vector<Entry> m_entries;
    QElapsedTimer m_clock;
    u64 m_ticket_lifetime_ms { 0 };
    size_t m_maximum_pending_tickets { 0 };
};

}
