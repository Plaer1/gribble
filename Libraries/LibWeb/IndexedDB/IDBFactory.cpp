/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibJS/HostClassBuilder.h>
#include <LibJS/Runtime/Realm.h>
#include <LibWeb/Bindings/MainThreadVM.h>
#include <LibWeb/HTML/EventLoop/EventLoop.h>
#include <LibWeb/HTML/Scripting/Environments.h>
#include <LibWeb/HTML/Scripting/WindowEnvironmentSettingsObject.h>
#include <LibWeb/IndexedDB/IDBFactory.h>

// The C ABI of the Rust implementation of IndexedDB, Libraries/LibWeb/Bindings/Rust/src/indexed_db/exports.rs.
extern "C" {
void* web_rust_indexed_db_create_factory(JSVM*, void* realm);
bool web_rust_indexed_db_cleanup_indexed_database_transactions(JSVM*, void* event_loop);
void web_rust_indexed_db_close_all_connections(JSVM*, void* realm);
}

namespace Web::IndexedDB {

GC::Ref<IDBFactory> IDBFactory::create(JS::Realm& realm)
{
    // The Rust factory is created once for this realm. Remember access on its exact settings object so hibernation
    // policy can conservatively protect later database activity without duplicating the Rust request path.
    HTML::WindowEnvironmentSettingsObject::note_sensitive_activity(HTML::relevant_settings_object(realm.global_object()), HTML::WindowEnvironmentSettingsObject::SensitiveActivity::IndexedDB);
    return *static_cast<IDBFactory*>(web_rust_indexed_db_create_factory(JS::HostABI::vm_to_abi(realm.vm()), &realm));
}

bool cleanup_indexed_database_transactions(HTML::EventLoop& event_loop)
{
    return web_rust_indexed_db_cleanup_indexed_database_transactions(JS::HostABI::vm_to_abi(JS::VM::the()), &event_loop);
}

void close_all_database_connections(JS::Realm& realm)
{
    web_rust_indexed_db_close_all_connections(JS::HostABI::vm_to_abi(realm.vm()), &realm);
}

}
