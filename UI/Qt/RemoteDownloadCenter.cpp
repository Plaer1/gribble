/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Assertions.h>
#include <AK/Find.h>
#include <AK/StdLibExtras.h>
#include <LibCore/Timer.h>
#include <UI/Qt/HubConnection.h>
#include <UI/Qt/RemoteDownloadCenter.h>

namespace Ladybird {

RemoteDownloadCenter& RemoteDownloadCenter::the()
{
    static RemoteDownloadCenter center;
    return center;
}

JsonValue RemoteDownloadCenter::request(JsonObject const& request)
{
    if (!HubConnection::the_if_connected()) {
        JsonObject result;
        result.set("ok"sv, false);
        result.set("error"sv, "The browser service is not connected."sv);
        return result;
    }
    auto response = HubConnection::the().download_center_request(JsonValue { request });
    return move(response.result);
}

void RemoteDownloadCenter::collect(u64 view_id, bool selection_only, bool text_links, Completion completion)
{
    auto request_id = m_next_collection_id++;
    if (request_id == 0) {
        request_id = m_next_collection_id++;
        VERIFY(request_id != 0);
    }
    if (m_pending_collections.size() >= maximum_pending_collections) {
        if (completion) {
            JsonObject result;
            result.set("ok"sv, false);
            result.set("error"sv, "Too many link-collection requests are waiting."sv);
            completion(move(result));
        }
        return;
    }
    auto timeout = Core::Timer::create_single_shot(AK::Duration::from_seconds(30), [this, request_id] {
        auto pending = m_pending_collections.take(request_id);
        if (!pending.has_value() || !pending->completion)
            return;
        JsonObject result;
        result.set("ok"sv, false);
        result.set("error"sv, "Link collection timed out."sv);
        pending->completion(move(result));
    });
    timeout->start();
    m_pending_collections.set(request_id, PendingCollection { view_id, move(completion), timeout });
    if (!HubConnection::the_if_connected()) {
        auto pending = m_pending_collections.take(request_id);
        if (pending.has_value() && pending->completion) {
            JsonObject result;
            result.set("ok"sv, false);
            result.set("error"sv, "The browser service is not connected."sv);
            pending->completion(move(result));
        }
        return;
    }
    HubConnection::the().async_view_collect_download_candidates(view_id, request_id, selection_only, text_links);
}

void RemoteDownloadCenter::did_collect(u64 view_id, u64 request_id, JsonValue result)
{
    auto pending = m_pending_collections.take(request_id);
    if (!pending.has_value())
        return;
    if (pending->view_id != view_id) {
        JsonObject stale;
        stale.set("ok"sv, false);
        stale.set("error"sv, "The tab changed while links were being collected."sv);
        result = move(stale);
    }
    if (pending->completion)
        pending->completion(move(result));
}

void RemoteDownloadCenter::did_change(JsonValue snapshot)
{
    m_last_snapshot = move(snapshot);

    // An observer may unregister itself or another observer while it runs. Snapshot IDs and look each one
    // up immediately before invocation so callbacks never use invalidated vector entries.
    Vector<u64> observer_ids;
    observer_ids.ensure_capacity(m_observers.size());
    for (auto const& observer : m_observers)
        observer_ids.append(observer->id);

    for (auto observer_id : observer_ids) {
        auto observer = AK::find_if(m_observers, [&](auto const& candidate) { return candidate->id == observer_id; });
        if (observer != m_observers.end()) {
            // Keep the ref-counted entry alive across callbacks that unregister or reorder observers.
            auto retained = *observer;
            if (retained->callback)
                retained->callback();
        }
    }
}

u64 RemoteDownloadCenter::add_observer(Observer observer)
{
    auto id = m_next_observer_id++;
    if (id == 0) {
        id = m_next_observer_id++;
        VERIFY(id != 0);
    }
    m_observers.append(make_ref_counted<ObserverEntry>(id, move(observer)));
    return id;
}

void RemoteDownloadCenter::remove_observer(u64 observer_id)
{
    m_observers.remove_first_matching([&](auto const& observer) { return observer->id == observer_id; });
}

void RemoteDownloadCenter::cancel_pending_collections()
{
    Vector<u64> request_ids;
    request_ids.ensure_capacity(m_pending_collections.size());
    for (auto const& [request_id, _] : m_pending_collections)
        request_ids.append(request_id);
    for (auto request_id : request_ids) {
        auto pending = m_pending_collections.take(request_id);
        if (!pending.has_value() || !pending->completion)
            continue;
        JsonObject result;
        result.set("ok"sv, false);
        result.set("error"sv, "The browser service disconnected before collection finished."sv);
        pending->completion(move(result));
    }
}

}
