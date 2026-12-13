/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibCore/EventLoop.h>
#include <LibGC/Function.h>
#include <LibGC/Heap.h>
#include <LibGC/Root.h>
#include <LibTest/TestCase.h>
#include <LibWeb/Bindings/MainThreadVM.h>
#include <LibWeb/Bindings/Testing.h>
#include <LibWeb/Bindings/WrapperWorld.h>
#include <LibWeb/DOM/Document.h>
#include <LibWeb/DOM/Event.h>
#include <LibWeb/DOM/EventTarget.h>
#include <LibWeb/HTML/EventLoop/EventLoop.h>
#include <LibWeb/HTML/Scripting/Environments.h>
#include <LibWeb/HTML/Window.h>

namespace {

struct CallbackWorld {
    GC::Root<Web::HTML::Window> window { Web::Bindings::create_a_window_for_testing() };
    GC::Root<Web::Bindings::WrapperWorld> world { GC::Heap::the().allocate<Web::Bindings::WrapperWorld>(Web::Bindings::WrapperWorldType::Extension) };
    GC::Root<GC::Cell> context { Web::Bindings::realm_execution_context_of_wrapper_world_for_window(*window, *world) };

    CallbackWorld()
    {
        auto& settings = window->relevant_settings_object();
        auto document = Web::DOM::Document::create(settings.page(), *window, settings.creation_url);
        window->set_associated_document(document);
        document->set_window(*window);
        Web::HTML::clean_up_after_running_script(settings);
    }

    bool eval(Utf16String const& source)
    {
        auto result = Web::Bindings::evaluate_script_in_realm_for_testing(*context, source);
        return result.type == Web::Bindings::ScriptResultForTesting::Type::Boolean && result.boolean;
    }
};

}

TEST_CASE(detached_world_listener_is_removed_before_wrapping_event)
{
    CallbackWorld worlds;
    auto target = GC::make_root(Web::DOM::EventTarget::create());
    Web::Bindings::define_global_in_realm_for_testing(*worlds.context, "target"_utf16_fly_string, *target);
    EXPECT(worlds.eval("globalThis.ran = false; target.addEventListener('detach', () => { ran = true; }); true"_utf16));
    auto& settings = worlds.window->relevant_settings_object();
    Web::Bindings::define_global_for_testing(settings, "target"_utf16_fly_string, *target);
    (void)Web::Bindings::evaluate_script_for_testing(settings, "target.addEventListener('detach', () => {})"_utf16);
    EXPECT_EQ(target->event_listener_count(), 2u);

    auto event = GC::make_root(Web::DOM::Event::create(settings, "detach"_utf16_fly_string));
    worlds.world->detach();
    EXPECT(target->dispatch_event(*event));
    EXPECT_EQ(target->event_listener_count(), 1u);
    EXPECT(!Web::Bindings::has_wrapper_in_realm_for_testing(*worlds.context, *event));
    EXPECT(worlds.eval("!ran"_utf16));
}

TEST_CASE(promise_jobs_preserve_null_realm_forwarding_and_skip_detached_world)
{
    Core::EventLoop event_loop;
    CallbackWorld worlds;
    auto checkpoint = [] {
        // Spinning sets aside the harness's execution contexts before taking the checkpoint.
        Web::HTML::main_thread_event_loop().spin_until(GC::create_function(GC::Heap::the(), [] { return true; }));
    };
    EXPECT(worlds.eval("globalThis.ran = false; Promise.resolve(1).then().then(() => { ran = true; }); true"_utf16));
    checkpoint();
    EXPECT(worlds.eval("ran"_utf16));

    EXPECT(worlds.eval("ran = false; Promise.resolve(1).then().then(() => { ran = true; }); true"_utf16));
    worlds.world->detach();
    auto& settings = worlds.window->relevant_settings_object();
    auto scheduled = Web::Bindings::evaluate_script_for_testing(settings, "globalThis.mainRan = false; Promise.resolve(1).then().then(() => { mainRan = true; }); true"_utf16);
    EXPECT(scheduled.type == Web::Bindings::ScriptResultForTesting::Type::Boolean && scheduled.boolean);
    checkpoint();
    auto main_result = Web::Bindings::evaluate_script_for_testing(settings, "mainRan"_utf16);
    EXPECT(main_result.type == Web::Bindings::ScriptResultForTesting::Type::Boolean && main_result.boolean);
    EXPECT(worlds.eval("!ran"_utf16));
}
