/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/OwnPtr.h>
#include <LibGC/Cell.h>
#include <LibGC/CellAllocator.h>
#include <LibGC/Ptr.h>
#include <LibGC/Root.h>
#include <LibGC/WeakHashMap.h>
#include <LibGC/WeakHashSet.h>
#include <LibGC/WeakInlines.h>
#include <LibGC/Weak.h>
#include <LibWeb/Bindings/PlatformObject.h>
#include <LibWeb/Bindings/RustInterface.h>
#include <LibWeb/Bindings/Wrappable.h>
#include <LibWeb/Export.h>
#include <LibWeb/Forward.h>

namespace Web::Bindings {

class WEB_API WrapperWorld final : public GC::Cell {
    GC_CELL(WrapperWorld, GC::Cell);
    GC_DECLARE_ALLOCATOR(WrapperWorld);

public:
    using Type = WrapperWorldType;

    explicit WrapperWorld(Type);
    virtual ~WrapperWorld() override;

    bool is_detached() const { return m_detached; }
    void detach();
    void enable_mutation_observer_tracking();
    bool register_mutation_observer(DOM::MutationObserver&);
    void unregister_mutation_observer(DOM::MutationObserver&);
    void disconnect_mutation_observers();
    void set_realm(JS::Realm&);

    [[nodiscard]] Type type() const { return m_type; }
    [[nodiscard]] bool is_main_world() const { return m_type == Type::Main; }

private:
    // NB: The wrappers that a world remembers are in the Rust bindings
    //     (Libraries/LibWeb/Bindings/Rust/src/bindings/wrapper.rs): the main world's in a slot of each wrappable, and
    //     any other world's in the data of its realm, as a world other than the main one has one realm.
    Type m_type { Type::Main };
    bool m_detached { false };
    bool m_tracks_mutation_observers { false };
    GC::Weak<JS::Realm> m_realm;
    Vector<GC::Weak<DOM::MutationObserver>> m_mutation_observers;
};

WEB_API bool has_cached_isolated_wrapper(JS::Realm&, Wrappable&);
WEB_API WrapperWorld& host_defined_wrapper_world(JS::Realm&);
WEB_API WrapperWorld const& host_defined_wrapper_world(JS::Realm const&);

template<typename T>
class WrapperWorldWeakValueCache {
public:
    AK_ALLOC_WITH_KMALLOC;

    [[nodiscard]] GC::Ptr<T> get(WrapperWorld const& wrapper_world)
    {
        return m_values.get(wrapper_world);
    }

    void set(WrapperWorld const& wrapper_world, GC::Ptr<T> value)
    {
        if (value)
            m_values.set(wrapper_world, *value);
        else
            m_values.remove(wrapper_world);
    }

    template<typename Callback>
    void for_each(Callback callback)
    {
        m_values.for_each_live_value([&](T& live_value) {
            auto value = GC::make_root(live_value);
            callback(*value);
        });
    }

    void clear()
    {
        m_values.clear();
    }

private:
    GC::WeakHashMap<WrapperWorld, T> m_values;
};

template<typename Key, typename Value>
class WrapperWorldWeakValueCacheMap {
public:
    // Returned cache references stay valid across rehashes (the caches live behind
    // an OwnPtr), but callers must not hold one across later calls into this map:
    // cache_for() and for_each() prune dead keys and may remove the referenced entry.
    [[nodiscard]] WrapperWorldWeakValueCache<Value>& cache_for(Key& key)
    {
        return *m_entries.ensure(key, [] { return make<WrapperWorldWeakValueCache<Value>>(); });
    }

    template<typename Callback>
    void for_each(Callback callback)
    {
        // The callback must not reenter this map through cache_for() or
        // for_each(); pruning or insertion would invalidate this iteration.
        m_entries.for_each_live_value([&](auto& cache) { callback(*cache); });
    }

    void clear() { m_entries.clear(); }

private:
    // The per-key cache is held behind an OwnPtr so this map can be embedded as a
    // member with only a forward declaration of Value (e.g. WindowProxy in
    // BrowsingContext). Value only needs to be complete where cache_for() is
    // instantiated and where this map is destroyed.
    GC::WeakHashMap<Key, NonnullOwnPtr<WrapperWorldWeakValueCache<Value>>> m_entries;
};

}
