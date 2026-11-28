/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibCore/EventLoop.h>
#include <AK/RefCounted.h>
#include <LibGC/CellAllocator.h>
#include <LibGC/Function.h>
#include <LibJS/Runtime/NativeFunction.h>
#include <LibJS/Runtime/Promise.h>
#include <LibJS/Script.h>
#include <LibTest/TestCase.h>
#include <LibWeb/Bindings/HostDefined.h>
#include <LibWeb/Bindings/Intrinsics.h>
#include <LibWeb/Bindings/MainThreadVM.h>
#include <LibWeb/Bindings/PlatformObject.h>
#include <LibWeb/Bindings/PrincipalHostDefined.h>
#include <LibWeb/Bindings/Wrappable.h>
#include <LibWeb/Bindings/WrapperWorld.h>
#include <LibWeb/DOM/Event.h>
#include <LibWeb/DOM/EventTarget.h>
#include <LibWeb/DOM/IDLEventListener.h>
#include <LibWeb/HTML/EventLoop/EventLoop.h>
#include <LibWeb/HTML/LocalTraversableNavigable.h>
#include <LibWeb/HTML/Window.h>
#include <LibWeb/Page/Page.h>
#include <LibWeb/Platform/FontPlugin.h>
#include <LibWeb/WebIDL/AbstractOperations.h>
#include <LibWeb/WebIDL/CallbackType.h>
#include <LibWeb/WebIDL/Promise.h>

static void install_test_host_defined(JS::Realm& realm, Web::Bindings::WrapperWorld::Type world_type, JS::Realm& principal_realm)
{
    auto intrinsics = realm.create<Web::Bindings::Intrinsics>(realm);
    auto wrapper_world = realm.heap().allocate<Web::Bindings::WrapperWorld>(world_type);
    realm.set_host_defined(realm.heap().allocate<Web::Bindings::HostDefined>(intrinsics, *wrapper_world, principal_realm));
}

struct ListenerCall : RefCounted<ListenerCall> {
    GC_HOLDS_NO_CELL_EDGES;

    bool value { false };
    size_t count { 0 };
};

TEST_CASE(extension_world_callback_uses_principal_settings_object)
{
    auto principal_realm = Web::Bindings::create_a_principal_javascript_realm();
    auto& vm = Web::Bindings::main_thread_vm();
    auto extension_execution_context = Web::Bindings::create_a_new_javascript_realm(vm, Web::HTML::CrossOriginIsolationMode::None, nullptr, nullptr);
    auto& extension_realm = *extension_execution_context->realm();
    install_test_host_defined(extension_realm, Web::Bindings::WrapperWorld::Type::Extension, *principal_realm);
    vm.push_execution_context(*extension_execution_context);

    auto callback_call = make_ref_counted<ListenerCall>();
    auto callback_function = JS::NativeFunction::create(extension_realm, GC::create_function(GC::Heap::the(), GC::captures(callback_call), [](auto& callback_call, JS::VM&) -> JS::ThrowCompletionOr<JS::Value> {
        ++callback_call->count;
        return JS::js_undefined(); }), 0);
    auto& principal_settings = Web::Bindings::principal_host_defined_environment_settings_object(*principal_realm);
    auto callback = GC::Heap::the().allocate<Web::WebIDL::CallbackType>(*callback_function, extension_realm);
    EXPECT(callback->callback_context.ptr() == &principal_settings);

    auto completion = Web::WebIDL::invoke_callback(*callback, {}, Web::WebIDL::ExceptionBehavior::Rethrow, {});
    EXPECT(!completion.is_abrupt());
    EXPECT_EQ(callback_call->count, 1u);

    auto setup_script = JS::Script::parse("globalThis.getterCalled = false; globalThis.operationCalled = false; globalThis.constructCalled = false; globalThis.operationObject = { get handleEvent() { getterCalled = true; return function() { operationCalled = true; }; } }; globalThis.CallbackConstructor = class { constructor() { constructCalled = true; } };"_utf16, extension_realm);
    VERIFY(!setup_script.is_error());
    auto setup_completion = vm.run(*setup_script.value());
    VERIFY(!setup_completion.is_throw_completion());

    auto operation_object = MUST(extension_realm.global_object().get("operationObject"_utf16_fly_string));
    auto operation_callback = GC::Heap::the().allocate<Web::WebIDL::CallbackType>(operation_object.as_object(), extension_realm);
    auto promise_operation_callback = GC::Heap::the().allocate<Web::WebIDL::CallbackType>(operation_object.as_object(), extension_realm, Web::WebIDL::OperationReturnsPromise::Yes);
    auto constructor_object = MUST(extension_realm.global_object().get("CallbackConstructor"_utf16_fly_string));
    auto constructor_callback = GC::Heap::the().allocate<Web::WebIDL::CallbackType>(constructor_object.as_object(), extension_realm);
    auto promise_callback = GC::Heap::the().allocate<Web::WebIDL::CallbackType>(*callback_function, extension_realm, Web::WebIDL::OperationReturnsPromise::Yes);

    Web::Bindings::host_defined_wrapper_world(extension_realm).detach();

    auto refused_invocation = Web::WebIDL::invoke_callback(*callback, {}, Web::WebIDL::ExceptionBehavior::Rethrow, {});
    EXPECT(refused_invocation.is_abrupt());
    EXPECT(&refused_invocation.value().as_object().shape().realm() == principal_realm.ptr());
    EXPECT_EQ(callback_call->count, 1u);
    auto refused_operation = Web::WebIDL::call_user_object_operation(*operation_callback, "handleEvent"_utf16_fly_string, {}, {}, Web::WebIDL::RefuseCallbackFromInactiveWindow::No);
    EXPECT(refused_operation.is_abrupt());
    EXPECT(&refused_operation.value().as_object().shape().realm() == principal_realm.ptr());
    EXPECT(!MUST(extension_realm.global_object().get("getterCalled"_utf16_fly_string)).as_bool());
    EXPECT(!MUST(extension_realm.global_object().get("operationCalled"_utf16_fly_string)).as_bool());
    auto refused_construction = Web::WebIDL::construct(*constructor_callback, {});
    EXPECT(refused_construction.is_abrupt());
    EXPECT(&refused_construction.value().as_object().shape().realm() == principal_realm.ptr());
    EXPECT(!MUST(extension_realm.global_object().get("constructCalled"_utf16_fly_string)).as_bool());

    auto refused_promise_operation = Web::WebIDL::call_user_object_operation(*promise_operation_callback, "handleEvent"_utf16_fly_string, {}, {}, Web::WebIDL::RefuseCallbackFromInactiveWindow::No);
    VERIFY(!refused_promise_operation.is_abrupt());
    auto& operation_promise = as<JS::Promise>(refused_promise_operation.value().as_object());
    EXPECT(operation_promise.state() == JS::Promise::State::Rejected);
    EXPECT(&operation_promise.shape().realm() == principal_realm.ptr());
    operation_promise.set_is_handled();

    auto rejected_callback_promise = Web::WebIDL::invoke_callback(*promise_callback, {}, Web::WebIDL::ExceptionBehavior::NotSpecified, {});
    VERIFY(!rejected_callback_promise.is_abrupt());
    auto& callback_promise = as<JS::Promise>(rejected_callback_promise.value().as_object());
    EXPECT(callback_promise.state() == JS::Promise::State::Rejected);
    EXPECT(&callback_promise.shape().realm() == principal_realm.ptr());
    EXPECT(&callback_promise.result().as_object().shape().realm() == principal_realm.ptr());
    callback_promise.set_is_handled();
    auto rejected_webidl_promise = Web::WebIDL::invoke_promise_callback(*promise_callback, {}, {});
    auto webidl_promise_object = rejected_webidl_promise->promise();
    auto& webidl_promise = as<JS::Promise>(*webidl_promise_object);
    EXPECT(webidl_promise.state() == JS::Promise::State::Rejected);
    EXPECT(&webidl_promise.shape().realm() == principal_realm.ptr());
    webidl_promise.set_is_handled();

    auto* popped_extension_execution_context = vm.pop_execution_context();
    EXPECT(popped_extension_execution_context == extension_execution_context.ptr());
    auto* popped_principal_execution_context = vm.pop_execution_context();
    EXPECT(popped_principal_execution_context == &principal_settings.realm_execution_context());
}

TEST_CASE(extension_world_event_listener_wraps_arguments_in_listener_realm)
{
    Core::EventLoop event_loop;
    Web::Platform::FontPlugin font_plugin(false);
    Web::Platform::FontPlugin::install(font_plugin);
    auto bootstrap_realm = Web::Bindings::create_a_principal_javascript_realm();
    auto& vm = Web::Bindings::main_thread_vm();
    // Dispatch checks the listener Window's active Document. The bare test realm
    // has no Document, so use the principal realm of a real active traversable.
    auto& page = Web::Bindings::principal_host_defined_page(*bootstrap_realm);
    auto traversable = Web::HTML::LocalTraversableNavigable::create_a_new_top_level_traversable(page, nullptr, {});
    page.set_top_level_traversable(traversable);
    auto principal_realm = GC::Ref { traversable->active_document()->window()->principal_realm() };
    auto& principal_settings = Web::Bindings::principal_host_defined_environment_settings_object(*principal_realm);
    vm.push_execution_context(principal_settings.realm_execution_context());
    auto extension_execution_context = Web::Bindings::create_a_new_javascript_realm(vm, Web::HTML::CrossOriginIsolationMode::None, nullptr, nullptr);
    auto& extension_realm = *extension_execution_context->realm();
    install_test_host_defined(extension_realm, Web::Bindings::WrapperWorld::Type::Extension, *principal_realm);
    vm.push_execution_context(*extension_execution_context);

    IGNORE_USE_IN_ESCAPING_LAMBDA auto event_target = Web::DOM::EventTarget::create();
    auto listener_call = make_ref_counted<ListenerCall>();
    auto callback_function = JS::NativeFunction::create(extension_realm, GC::create_function(GC::Heap::the(), GC::captures(event_target, extension_realm, listener_call), [](auto& event_target, auto& extension_realm, auto& listener_call, JS::VM& vm) -> JS::ThrowCompletionOr<JS::Value> {
        ++listener_call->count;

        auto this_value = vm.this_value();
        EXPECT(this_value.is_object());
        EXPECT(&this_value.as_object().shape().realm() == &extension_realm);
        EXPECT(Web::Bindings::impl_from<Web::DOM::EventTarget>(&this_value.as_object()) == event_target.ptr());

        auto event_value = vm.argument(0);
        EXPECT(event_value.is_object());
        EXPECT(&event_value.as_object().shape().realm() == &extension_realm);
        EXPECT(Web::Bindings::impl_from<Web::DOM::Event>(&event_value.as_object()));

        auto current_target = TRY(event_value.as_object().internal_get(JS::PropertyKey { "currentTarget"_utf16_fly_string }, event_value));
        EXPECT(current_target.is_object());
        EXPECT(&current_target.as_object().shape().realm() == &extension_realm);
        EXPECT(Web::Bindings::impl_from<Web::DOM::EventTarget>(&current_target.as_object()) == event_target.ptr());

        return JS::js_undefined(); }), 1);
    auto callback = GC::Heap::the().allocate<Web::WebIDL::CallbackType>(*callback_function, extension_realm);
    EXPECT(callback->callback_context.ptr() == &principal_settings);
    auto listener = Web::DOM::IDLEventListener::create(*callback);
    event_target->add_event_listener_without_options("world-callback-test"_utf16_fly_string, *listener);

    auto principal_listener_call = make_ref_counted<ListenerCall>();
    auto principal_callback_function = JS::NativeFunction::create(*principal_realm, GC::create_function(GC::Heap::the(), GC::captures(principal_listener_call), [](auto& principal_listener_call, JS::VM&) -> JS::ThrowCompletionOr<JS::Value> {
        ++principal_listener_call->count;
        return JS::js_undefined(); }), 1, "principal-listener"_utf16_fly_string, GC::Ptr<JS::Realm> { principal_realm.ptr() });
    EXPECT(principal_callback_function->realm() == principal_realm.ptr());
    auto principal_callback = GC::Heap::the().allocate<Web::WebIDL::CallbackType>(*principal_callback_function, principal_settings);
    auto principal_listener = Web::DOM::IDLEventListener::create(*principal_callback);
    event_target->add_event_listener_without_options("world-callback-test"_utf16_fly_string, *principal_listener);

    auto event = Web::DOM::Event::create("world-callback-test"_fly_string, 0);
    EXPECT(event_target->dispatch_event(*event));
    EXPECT_EQ(listener_call->count, 1u);
    EXPECT_EQ(principal_listener_call->count, 1u);

    auto detached_target = Web::DOM::EventTarget::create();
    auto detached_target_listener_call = make_ref_counted<ListenerCall>();
    auto detached_callback_function = JS::NativeFunction::create(extension_realm, GC::create_function(GC::Heap::the(), GC::captures(detached_target_listener_call), [](auto& detached_target_listener_call, JS::VM&) -> JS::ThrowCompletionOr<JS::Value> {
        detached_target_listener_call->value = true;
        return JS::js_undefined(); }), 0);
    auto detached_callback = GC::Heap::the().allocate<Web::WebIDL::CallbackType>(*detached_callback_function, extension_realm);
    auto detached_listener = Web::DOM::IDLEventListener::create(*detached_callback);
    detached_target->add_event_listener_without_options("world-callback-test"_utf16_fly_string, *detached_listener);

    auto& wrapper_world = Web::Bindings::host_defined_wrapper_world(extension_realm);
    EXPECT(!wrapper_world.wrapper_for(*detached_target, extension_realm));
    wrapper_world.detach();

    auto event_after_detach = Web::DOM::Event::create("world-callback-test"_fly_string, 0);
    EXPECT(event_target->dispatch_event(*event_after_detach));
    EXPECT_EQ(listener_call->count, 1u);
    EXPECT_EQ(principal_listener_call->count, 2u);
    auto event_for_detached_target = Web::DOM::Event::create("world-callback-test"_fly_string, 0);
    EXPECT(detached_target->dispatch_event(*event_for_detached_target));
    EXPECT(!detached_target_listener_call->value);
    EXPECT(!detached_target->has_event_listener("world-callback-test"_utf16_fly_string));
    EXPECT(!wrapper_world.wrapper_for(*detached_target, extension_realm));

    auto* popped_extension_execution_context = vm.pop_execution_context();
    EXPECT(popped_extension_execution_context == extension_execution_context.ptr());
    auto* popped_principal_execution_context = vm.pop_execution_context();
    EXPECT(popped_principal_execution_context == &principal_settings.realm_execution_context());
    EXPECT(vm.pop_execution_context() == &Web::Bindings::principal_host_defined_environment_settings_object(*bootstrap_realm).realm_execution_context());
}

TEST_CASE(promise_jobs_preserve_null_realm_forwarding_and_skip_detached_world)
{
    auto principal_realm = Web::Bindings::create_a_principal_javascript_realm();
    auto& vm = Web::Bindings::main_thread_vm();

    auto principal_script = JS::Script::parse("let principalReactionRan = false; Promise.resolve(1).then().then(() => { principalReactionRan = true; });"_utf16, *principal_realm);
    VERIFY(!principal_script.is_error());
    auto principal_completion = vm.run(*principal_script.value());
    VERIFY(!principal_completion.is_throw_completion());

    auto extension_execution_context = Web::Bindings::create_a_new_javascript_realm(vm, Web::HTML::CrossOriginIsolationMode::None, nullptr, nullptr);
    auto& extension_realm = *extension_execution_context->realm();
    install_test_host_defined(extension_realm, Web::Bindings::WrapperWorld::Type::Extension, *principal_realm);
    vm.push_execution_context(*extension_execution_context);

    auto extension_script = JS::Script::parse("let liveExtensionReactionRan = false; Promise.resolve(1).then().then(() => { liveExtensionReactionRan = true; });"_utf16, extension_realm);
    VERIFY(!extension_script.is_error());
    auto extension_completion = vm.run(*extension_script.value());
    VERIFY(!extension_completion.is_throw_completion());

    auto* popped_extension_execution_context = vm.pop_execution_context();
    EXPECT(popped_extension_execution_context == extension_execution_context.ptr());
    auto& principal_settings = Web::Bindings::principal_host_defined_environment_settings_object(*principal_realm);
    auto* popped_principal_execution_context = vm.pop_execution_context();
    EXPECT(popped_principal_execution_context == &principal_settings.realm_execution_context());

    // The first empty reaction has no handler and therefore a null realm. It forwards fulfillment
    // into the next promise, whose callback reaction has the callback's explicit realm.
    Web::HTML::main_thread_event_loop().perform_a_microtask_checkpoint();

    auto evaluate_boolean = [](JS::Realm& realm, JS::ExecutionContext& execution_context, Utf16String source) {
        auto script = JS::Script::parse(move(source), realm);
        VERIFY(!script.is_error());
        auto& vm = realm.vm();
        vm.push_execution_context(execution_context);
        auto completion = vm.run(*script.value());
        EXPECT(vm.pop_execution_context() == &execution_context);
        VERIFY(!completion.is_throw_completion());
        return completion.value().as_bool();
    };
    EXPECT(evaluate_boolean(*principal_realm, principal_settings.realm_execution_context(), "principalReactionRan"_utf16));
    EXPECT(evaluate_boolean(extension_realm, *extension_execution_context, "liveExtensionReactionRan"_utf16));

    vm.push_execution_context(*extension_execution_context);
    auto detached_script = JS::Script::parse("let detachedExtensionReactionRan = false; Promise.resolve(1).then().then(() => { detachedExtensionReactionRan = true; });"_utf16, extension_realm);
    VERIFY(!detached_script.is_error());
    auto detached_completion = vm.run(*detached_script.value());
    VERIFY(!detached_completion.is_throw_completion());
    Web::Bindings::host_defined_wrapper_world(extension_realm).detach();
    EXPECT(vm.pop_execution_context() == extension_execution_context.ptr());

    // Null-realm forwarding still runs; the later explicit-realm extension reaction is refused.
    Web::HTML::main_thread_event_loop().perform_a_microtask_checkpoint();
    EXPECT(!evaluate_boolean(extension_realm, *extension_execution_context, "detachedExtensionReactionRan"_utf16));
}
