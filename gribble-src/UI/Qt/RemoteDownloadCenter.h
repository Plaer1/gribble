/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Function.h>
#include <AK/HashMap.h>
#include <AK/JsonObject.h>
#include <AK/JsonValue.h>
#include <AK/NonnullRefPtr.h>
#include <AK/RefPtr.h>
#include <AK/RefCounted.h>
#include <LibCore/Timer.h>
#include <AK/Types.h>
#include <AK/Vector.h>

namespace Ladybird {

// A small native bridge for the Hub-owned Download Center queue and DOM collector.
// The table/model and window lifecycle remain in the Qt UI owner.
class RemoteDownloadCenter {
public:
    using Completion = Function<void(JsonValue)>;
    using Observer = Function<void()>;

    static RemoteDownloadCenter& the();

    // Small queue/preferences requests are synchronous over the existing authenticated Hub connection.
    // Every request must carry its invoking viewId; the Hub derives session/privacy from that live view.
    JsonValue request(JsonObject const&);

    // Collects from the current native view through the Hub/WebContent broker. This never runs page script
    // or starts a transfer. Completion is one-shot; requests that become stale are reported as skipped.
    void collect(u64 view_id, bool selection_only, bool text_links, Completion);

    // HubConnection forwards the corresponding IPC callbacks here.
    void did_collect(u64 view_id, u64 request_id, JsonValue);
    void did_change(JsonValue snapshot);
    // Returns a copy of the latest compact invalidation event, not the queue snapshot.
    JsonValue last_change() const { return m_last_snapshot; }
    void cancel_pending_collections();

    u64 add_observer(Observer);
    void remove_observer(u64 observer_id);

private:
    RemoteDownloadCenter() = default;

    struct PendingCollection {
        u64 view_id { 0 };
        Completion completion;
        NonnullRefPtr<Core::Timer> timeout;
    };
    struct ObserverEntry : public RefCounted<ObserverEntry> {
        ObserverEntry(u64 id, Observer callback)
            : id(id)
            , callback(move(callback))
        {
        }
        u64 id { 0 };
        Observer callback;
    };

    static constexpr size_t maximum_pending_collections = 64;
    HashMap<u64, PendingCollection> m_pending_collections;
    Vector<NonnullRefPtr<ObserverEntry>> m_observers;
    u64 m_next_collection_id { 1 };
    u64 m_next_observer_id { 1 };
    JsonValue m_last_snapshot;
};

}
