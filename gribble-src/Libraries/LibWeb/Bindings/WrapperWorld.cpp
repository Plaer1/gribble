/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibGC/Heap.h>
#include <LibGC/WeakInlines.h>
#include <LibJS/Runtime/Realm.h>
#include <LibWeb/Bindings/HostDefined.h>
#include <LibWeb/Bindings/PlatformObject.h>
#include <LibWeb/Bindings/Wrappable.h>
#include <LibWeb/Bindings/WrapperWorld.h>
#include <LibWeb/DOM/MutationObserver.h>

namespace Web::Bindings {

GC_DEFINE_ALLOCATOR(WrapperWorld);

WrapperWorld::WrapperWorld(Type type)
    : m_type(type)
{
}

WrapperWorld::~WrapperWorld() = default;

extern "C" void web_bindings_clear_world_wrappers(JS::Realm*);
extern "C" bool web_bindings_has_cached_isolated_wrapper(JS::Realm*, Wrappable*);
bool has_cached_isolated_wrapper(JS::Realm& realm, Wrappable& wrappable)
{
    VERIFY(!host_defined_wrapper_world(realm).is_main_world());
    return web_bindings_has_cached_isolated_wrapper(&realm, &wrappable);
}

extern "C" bool web_bindings_wrapper_world_is_detached(WrapperWorld*);

bool web_bindings_wrapper_world_is_detached(WrapperWorld* world)
{
    return world->is_detached();
}

void WrapperWorld::set_realm(JS::Realm& realm)
{
    m_realm = realm;
}

void WrapperWorld::detach()
{
    VERIFY(!is_main_world());
    if (m_detached)
        return;
    m_detached = true;
    disconnect_mutation_observers();
    if (m_realm)
        web_bindings_clear_world_wrappers(m_realm.ptr().ptr());
}

void WrapperWorld::enable_mutation_observer_tracking()
{
    VERIFY(m_type == Type::Extension);
    VERIFY(!m_detached);
    m_tracks_mutation_observers = true;
}

bool WrapperWorld::register_mutation_observer(DOM::MutationObserver& observer)
{
    if (!m_tracks_mutation_observers)
        return true;
    if (m_detached)
        return false;

    constexpr size_t maximum_extension_world_mutation_observers = 1024;
    m_mutation_observers.remove_all_matching([](auto const& weak_observer) { return !weak_observer; });
    for (auto const& weak_observer : m_mutation_observers) {
        if (weak_observer.ptr().ptr() == &observer)
            return true;
    }
    if (m_mutation_observers.size() >= maximum_extension_world_mutation_observers)
        return false;
    m_mutation_observers.append(GC::Weak<DOM::MutationObserver> { observer });
    return true;
}

void WrapperWorld::unregister_mutation_observer(DOM::MutationObserver& observer)
{
    if (!m_tracks_mutation_observers)
        return;
    m_mutation_observers.remove_all_matching([&](auto const& weak_observer) {
        return weak_observer.ptr().ptr() == &observer;
    });
}

void WrapperWorld::disconnect_mutation_observers()
{
    if (!m_tracks_mutation_observers || m_mutation_observers.is_empty())
        return;

    GC::RootVector<GC::Ref<DOM::MutationObserver>> observers;
    for (auto const& weak_observer : m_mutation_observers) {
        if (weak_observer)
            observers.append(*weak_observer);
    }
    m_mutation_observers.clear();

    for (auto observer : observers)
        observer->disconnect();
}

WrapperWorld& host_defined_wrapper_world(JS::Realm& realm)
{
    return *host_defined_of(realm).wrapper_world;
}

WrapperWorld const& host_defined_wrapper_world(JS::Realm const& realm)
{
    return *host_defined_of(realm).wrapper_world;
}

}
