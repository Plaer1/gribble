/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/HashMap.h>
#include <AK/NonnullOwnPtr.h>
#include <AK/Optional.h>
#include <AK/RefPtr.h>
#include <LibWebView/Export.h>
#include <LibWebView/TabModel.h>

namespace WebView {

class ViewImplementation;
class HibernationCoordinator;

class TabHost {
public:
    virtual ~TabHost() = default;
    // Returns the view owned by this host adapter, if it represents one. The pointer is process-local and must not be retained.
    virtual ViewImplementation const* view_implementation() const { return nullptr; }
};

class TabHostRegistry;

class TabHostRegistryOrigin final : public RefCounted<TabHostRegistryOrigin> {
    friend class TabHostRegistry;

    TabHostRegistryOrigin() = default;
};

struct TabHostActivationTicket {
    SessionTabId tab_id { 0 };
    SessionWindowId window_id { 0 };
    u64 generation { 0 };
    u64 serial { 0 };

    bool operator==(TabHostActivationTicket const& other) const
    {
        return tab_id == other.tab_id && window_id == other.window_id && generation == other.generation && serial == other.serial && m_origin.ptr() == other.m_origin.ptr();
    }

private:
    friend class TabHostRegistry;
    TabHostActivationTicket(SessionTabId tab, SessionWindowId window, u64 generation, u64 serial, NonnullRefPtr<TabHostRegistryOrigin> origin)
        : tab_id(tab)
        , window_id(window)
        , generation(generation)
        , serial(serial)
        , m_origin(move(origin))
    {
    }
    NonnullRefPtr<TabHostRegistryOrigin> m_origin;
};

struct TabHostBeginLoadResult {
    enum class Outcome : u8 {
        Started,
        AlreadyPending,
        ExistingHost,
    };

    Outcome outcome { Outcome::Started };
    Optional<TabHostActivationTicket> ticket {};
};

class WEBVIEW_API TabHostRegistry {
public:
    explicit TabHostRegistry(TabModel&);
    ~TabHostRegistry();

    TabHostRegistry(TabHostRegistry const&) = delete;
    TabHostRegistry& operator=(TabHostRegistry const&) = delete;

    // Reserves an attempt to create a host. This does not select/activate the tab, invoke a factory, or start network work.
    ErrorOr<TabHostBeginLoadResult> begin_load(SessionTabId);
    ErrorOr<void> complete(TabHostActivationTicket const&, NonnullOwnPtr<TabHost>);
    ErrorOr<void> fail(TabHostActivationTicket const&);
    // Rolls back only an exact, unhosted Hibernated->Loading wake reservation after its durable wake claim was reset.
    ErrorOr<void> rollback_hibernated_load(Badge<HibernationCoordinator>, TabHostActivationTicket const&, u64 hibernated_generation);
    // Explicit destructive invalidation releases a host; Live becomes Failed so callers can retry without claiming hibernation.
    ErrorOr<void> invalidate(SessionTabId);
    // Hibernation is an explicit two-phase transition, distinct from invalidate(). begin_hibernate() moves a Live record
    // to Hibernating while the registry keeps its host, so the owner can capture and persist state. abort_hibernate()
    // returns it to Live. commit_hibernate() publishes Hibernated (generation + 1) before releasing the host, so a
    // later begin_load() creates exactly one replacement host.
    ErrorOr<void> begin_hibernate(SessionTabId, u64 expected_generation);
    ErrorOr<void> abort_hibernate(SessionTabId, u64 expected_generation);
    ErrorOr<void> commit_hibernate(SessionTabId, u64 expected_generation);
    // A move preserves the owned host; the owner calls this after reparenting its UI host.
    ErrorOr<void> rebind_to_current_window(SessionTabId, u64 expected_generation);

    // Call explicitly from the owner’s model-change observer; this registry does not replace TabModel’s callback.
    ErrorOr<void> reconcile(TabModelDelta const&);

    // Metadata/host lookup never materializes a host. Stale lifecycle/generation slots are released; moved hosts remain owned but hidden until rebind.
    TabHost* host(SessionTabId);
    bool has_pending_load(SessionTabId) const;
    size_t host_count() const { return m_hosts.size(); }
    size_t pending_load_count() const { return m_pending_loads.size(); }

private:
    struct HostEntry {
        SessionWindowId window_id { 0 };
        u64 generation { 0 };
        NonnullOwnPtr<TabHost> host;
    };

    bool owns_ticket(TabHostActivationTicket const&) const;
    bool is_current_pending(TabHostActivationTicket const&) const;
    void release_stale_host(SessionTabId);

    TabModel& m_model;
    NonnullRefPtr<TabHostRegistryOrigin> m_origin;
    HashMap<SessionTabId, HostEntry> m_hosts;
    HashMap<SessionTabId, TabHostActivationTicket> m_pending_loads;
    u64 m_next_serial { 1 };
    bool m_is_destroying { false };
};

}
