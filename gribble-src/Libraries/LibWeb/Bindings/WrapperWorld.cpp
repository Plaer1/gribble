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

static void verify_cache_entry(WrapperWorld const& world, Wrappable const& wrappable, JS::HostObject const& wrapper)
{
    VERIFY(wrapper.shape().realm().host_defined());
    VERIFY(&host_defined_wrapper_world(wrapper.shape().realm()) == &world);
    VERIFY(wrappable_impl_from(&wrapper) == &wrappable);
}

WrapperWorld::WrapperWorld(Type type)
    : m_type(type)
{
}

WrapperWorld::~WrapperWorld() = default;

void WrapperWorld::finalize()
{
    // If the world itself has become unreachable, its embedder may not have run
    // the normal detach path. LibGC clears weak pointers before finalizers, so
    // any remaining preserved wrappables are safe to visit here. Do this before
    // checking the invariant below; finalizers run in allocation-block order,
    // so an owning Document cannot be relied on to finalize first.
    if (!is_main_world() && !is_detached())
        detach();

    Base::finalize();
    VERIFY(is_main_world() || is_detached() || m_preserved_wrappables.is_empty() || heap().is_collecting_everything());
}

void WrapperWorld::detach()
{
    VERIFY(!is_main_world());
    if (m_detached)
        return;
    m_detached = true;
    disconnect_mutation_observers();
    for (auto& wrappable : m_preserved_wrappables)
        wrappable.clear_preserved_wrappers(*this);
    m_preserved_wrappables.clear();
    m_wrappers.clear();
    m_rust_wrappers.clear();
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

void WrapperWorld::register_preserved_wrappable(GCAllocatedWrappable& wrappable)
{
    VERIFY(!is_main_world());
    VERIFY(!is_detached());
    m_preserved_wrappables.set(wrappable);
}

GC::Ptr<JS::HostObject> WrapperWorld::wrapper_for(Wrappable const& wrappable, JS::Realm& realm) const
{
    if (is_main_world()) {
        if (auto wrapper = wrappable.cached_main_world_wrapper(*this))
            return wrapper;
        return nullptr;
    }

    if (auto* wrapper = m_wrappers.get(wrappable)) {
        VERIFY(&wrapper->shape().realm() == &realm);
        return const_cast<JS::HostObject*>(wrapper);
    }
    return nullptr;
}

void WrapperWorld::set_wrapper(Wrappable& wrappable, JS::HostObject& wrapper)
{
    VERIFY(!is_detached());
    verify_cache_entry(*this, wrappable, wrapper);

    if (is_main_world()) {
        wrappable.set_cached_main_world_wrapper(wrapper);
        return;
    }

    if (auto* existing = m_wrappers.get(wrappable)) {
        VERIFY(existing == &wrapper);
        VERIFY(&existing->shape().realm() == &wrapper.shape().realm());
        return;
    }
    m_wrappers.set(wrappable, wrapper);
}

void WrapperWorld::clear_wrapper(Wrappable& wrappable, JS::HostObject const& wrapper)
{
    verify_cache_entry(*this, wrappable, wrapper);

    if (is_main_world()) {
        wrappable.clear_cached_main_world_wrapper(wrapper);
        return;
    }

    if (auto* existing = m_wrappers.get(wrappable)) {
        VERIFY(existing == &wrapper);
        m_wrappers.remove(wrappable);
    }
}

GC::Ptr<JS::HostObject> WrapperWorld::rust_wrapper_for(RustInterfaceCell const& cell, JS::Realm& realm) const
{
    VERIFY(!is_main_world());
    auto* wrapper = m_rust_wrappers.get(cell);
    if (!wrapper)
        return nullptr;
    VERIFY(&wrapper->shape().realm() == &realm);
    return const_cast<JS::HostObject*>(wrapper);
}

void WrapperWorld::set_rust_wrapper(RustInterfaceCell& cell, JS::HostObject& wrapper)
{
    VERIFY(!is_main_world());
    VERIFY(!is_detached());
    VERIFY(wrapper.shape().realm().host_defined());
    VERIFY(&host_defined_wrapper_world(wrapper.shape().realm()) == this);
    VERIFY(JS::host_data_of(wrapper).ptr() == GC::as_cell(&cell));
    // NB: The entry of a wrapper that was collected stays in the map until the map prunes it. get() does not return
    //     the wrapper of such an entry, and set() replaces it.
    VERIFY(!m_rust_wrappers.get(cell));
    m_rust_wrappers.set(cell, wrapper);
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
