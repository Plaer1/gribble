/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

//! Wrapper worlds, see Documentation/WrapperArchitecture.md.

use core::cell::{Cell, OnceCell};
use core::ffi::c_void;
use core::ptr::NonNull;

use ak::Utf16String;
use libjs_rust::api::{EmbedderCell, EmbedderClass, EmbedderValue, Gc, GcRefCell, GcWeak, MarkedVec, Trace, Vm};
use liburl_rust::FfiOrigin;
use liburl_rust::origin::Origin;

use crate::bindings::interface::{Ref, Wrapped};
use crate::bindings::lent_string::LentUtf16String;
use crate::bindings::wrapper::WorldWrappers;
use crate::dom::mutation_observer::MutationObserver;
use crate::html::environments::agent_data;

#[derive(Clone, Copy, PartialEq, Eq)]
enum WrapperWorldType {
    Main,
    Extension,
}

#[derive(Trace)]
pub(crate) struct WrapperWorldData {
    #[gc(untraced)]
    r#type: WrapperWorldType,

    /// The wrappers that a world other than the main one remembers and preserves, whichever realm of the world they are
    /// in. Those of the main world are in a slot of each wrappable.
    wrappers: WorldWrappers,
    #[gc(untraced)]
    is_userscript: bool,
    #[gc(untraced)]
    detached: Cell<bool>,
    observers: GcRefCell<Vec<GcWeak<EmbedderCell<Wrapped<MutationObserver>>>>>,

    /// An origin of the world's own, other than that of its window, which the requests of its script to URLs of that
    /// origin have. Its owner decides it once.
    #[gc(untraced)]
    origin: OnceCell<Option<Origin>>,

    /// Whether script of the world may compile strings, and WebAssembly bytes, unless it is the main world.
    #[gc(untraced)]
    allows_eval: Cell<bool>,
    #[gc(untraced)]
    allows_wasm: Cell<bool>,
}

static WRAPPER_WORLD_CLASS: EmbedderClass<WrapperWorldData> = EmbedderClass::new("WrapperWorld");

impl EmbedderValue for WrapperWorldData {
    const CLASS: &'static EmbedderClass<Self> = &WRAPPER_WORLD_CLASS;
}

/// The identity of one observable world of wrappers. Each Window has one realm per world: its principal realm in the
/// main world, and in a world other than the main one a realm that is created the first time script of that world needs
/// it, see crate::bindings::world_realms. An object has one wrapper per world, in the realm that its relevant global
/// object has in the world.
#[derive(Clone, Copy, PartialEq, Eq, Trace)]
pub(crate) struct WrapperWorld(Gc<EmbedderCell<WrapperWorldData>>);

impl WrapperWorld {
    fn create(vm: &Vm, r#type: WrapperWorldType, is_userscript: bool) -> Self {
        Self(WRAPPER_WORLD_CLASS.allocate(vm, |_| WrapperWorldData {
            r#type,
            wrappers: WorldWrappers::default(),
            is_userscript,
            detached: Cell::new(false),
            observers: GcRefCell::new(Vec::new()),
            origin: OnceCell::new(),
            allows_eval: Cell::new(true),
            allows_wasm: Cell::new(true),
        }))
    }

    /// # Safety
    ///
    /// `cell` must be a live cell from cell().
    pub(crate) unsafe fn from_cell(cell: NonNull<c_void>) -> Self {
        // SAFETY: Guaranteed by the caller.
        Self(unsafe { Gc::from_non_null(cell.cast()) })
    }

    /// The cell of the world, as C++ keeps it.
    pub(crate) fn cell(self) -> NonNull<c_void> {
        self.0.as_non_null().cast()
    }

    pub(crate) fn is_main_world(self) -> bool {
        self.0.r#type == WrapperWorldType::Main
    }

    pub(crate) fn wrappers(&self) -> &WorldWrappers {
        assert!(
            !self.is_main_world(),
            "the wrappers of the main world are in their wrappables"
        );
        &self.0.wrappers
    }

    pub(crate) fn origin(&self) -> Option<&Origin> {
        self.0.origin.get()?.as_ref()
    }

    pub(crate) fn allows_compilation(self, wasm: bool) -> bool {
        if wasm {
            self.0.allows_wasm.get()
        } else {
            self.0.allows_eval.get()
        }
    }
}

/// A weak reference to a wrapper world.
#[derive(Trace)]
pub(crate) struct WeakWrapperWorld(GcWeak<EmbedderCell<WrapperWorldData>>);

impl WeakWrapperWorld {
    pub(crate) fn new(vm: &Vm, world: WrapperWorld) -> Self {
        Self(GcWeak::new(vm.heap(), world.0))
    }

    pub(crate) fn get(&self) -> Option<WrapperWorld> {
        self.0.get().map(WrapperWorld)
    }
}

/// The main world of the surrounding agent, which the first call creates.
pub(crate) fn main_world(vm: &Vm) -> WrapperWorld {
    let agent_data = agent_data(vm);
    agent_data.main_world.get().unwrap_or_else(|| {
        let world = WrapperWorld::create(vm, WrapperWorldType::Main, false);
        agent_data.main_world.set(Some(world));
        world
    })
}

/// The world other than the main one of the name, as that of a browser extension, of the surrounding agent. The first
/// call for a name creates the world, which the agent keeps from then on.
pub(crate) fn extension_world(vm: &Vm, name: &Utf16String) -> WrapperWorld {
    let agent_data = agent_data(vm);
    if let Some(world) = agent_data.extension_worlds.borrow().get(name) {
        return *world;
    }
    let world = WrapperWorld::create(vm, WrapperWorldType::Extension, false);
    agent_data.extension_worlds.borrow_mut(vm).insert(name.clone(), world);
    world
}

/// extension_world(), for C++.
#[unsafe(no_mangle)]
pub extern "C" fn web_bindings_extension_world(name: LentUtf16String<'_>) -> NonNull<c_void> {
    extension_world(Vm::of_this_thread(), &name.to_utf16_string()).cell()
}

/// # Safety
///
/// `world` must be the live cell of a wrapper world.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn web_bindings_wrapper_world_origin_is_decided(world: NonNull<c_void>) -> bool {
    // SAFETY: Guaranteed by the caller.
    unsafe { WrapperWorld::from_cell(world) }.0.origin.get().is_some()
}

/// Decides the origin of the wrapper world, which is null if it has none of its own.
///
/// # Safety
///
/// `world` must be the live cell of a wrapper world whose origin is not decided, and `origin` valid for the call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn web_bindings_decide_wrapper_world_origin(world: NonNull<c_void>, origin: Option<&FfiOrigin>) {
    // SAFETY: Guaranteed by the caller.
    let (world, origin) = unsafe { (WrapperWorld::from_cell(world), origin.map(|origin| origin.to_origin())) };
    world
        .0
        .origin
        .set(origin)
        .expect("the origin of a wrapper world is decided once");
}

/// # Safety
///
/// `world` must be the live cell of a wrapper world.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn web_bindings_restrict_compilation_in_wrapper_world(
    world: NonNull<c_void>,
    allows_eval: bool,
    allows_wasm: bool,
) {
    // SAFETY: Guaranteed by the caller.
    let world = unsafe { WrapperWorld::from_cell(world) };
    world.0.allows_eval.set(allows_eval);
    world.0.allows_wasm.set(allows_wasm);
}

impl WrapperWorld {
    pub(crate) fn is_detached(self) -> bool {
        self.0.detached.get()
    }

    pub(crate) fn register_observer(self, vm: &Vm, observer: Ref<MutationObserver>) -> bool {
        if !self.0.is_userscript {
            return true;
        }
        if self.is_detached() {
            return false;
        }
        let mut observers = self.0.observers.borrow_mut(Vm::of_this_thread());
        observers.retain(|entry| entry.get().is_some());
        if observers.iter().any(|entry| entry.get() == Some(observer)) {
            return true;
        }
        if observers.len() >= 1024 {
            return false;
        }
        observers.push(GcWeak::new(vm.heap(), observer));
        true
    }

    pub(crate) fn unregister_observer(self, observer: Ref<MutationObserver>) {
        if self.0.is_userscript {
            self.0
                .observers
                .borrow_mut(Vm::of_this_thread())
                .retain(|entry| entry.get().is_some_and(|entry| entry != observer));
        }
    }

    fn disconnect_observers(self, vm: &Vm) {
        let observers = MarkedVec::new(vm);
        for observer in core::mem::take(&mut *self.0.observers.borrow_mut(vm))
            .iter()
            .filter_map(GcWeak::get)
        {
            observers.push(observer);
        }
        for observer in observers.values().iter() {
            MutationObserver::disconnect_from_nodes(observer, vm);
        }
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn web_bindings_create_userscript_world() -> NonNull<c_void> {
    WrapperWorld::create(Vm::of_this_thread(), WrapperWorldType::Extension, true).cell()
}

// SAFETY: Each world argument is the live ForeignCell retained by ScriptWorld.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn web_bindings_wrapper_world_is_detached(world: NonNull<c_void>) -> bool {
    unsafe { WrapperWorld::from_cell(world) }.is_detached()
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn web_bindings_disconnect_world_observers(world: NonNull<c_void>) {
    unsafe { WrapperWorld::from_cell(world) }.disconnect_observers(Vm::of_this_thread());
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn web_bindings_detach_userscript_world(world: NonNull<c_void>) {
    let world = unsafe { WrapperWorld::from_cell(world) };
    assert!(world.0.is_userscript);
    if !world.0.detached.replace(true) {
        world.disconnect_observers(Vm::of_this_thread());
        world.wrappers().clear();
    }
}
