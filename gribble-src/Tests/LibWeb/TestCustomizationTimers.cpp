/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/RefCounted.h>
#include <AK/ScopeGuard.h>
#include <LibCore/AnonymousBuffer.h>
#include <LibCore/EventLoop.h>
#include <LibCore/Timer.h>
#include <LibGC/CellAllocator.h>
#include <LibGC/Function.h>
#include <LibGfx/SystemTheme.h>
#include <LibJS/Runtime/NativeFunction.h>
#include <LibJS/Runtime/Realm.h>
#include <LibTest/TestCase.h>
#include <LibWeb/Bindings/HostDefined.h>
#include <LibWeb/Bindings/Wrappable.h>
#include <LibWeb/Bindings/MainThreadVM.h>
#include <LibWeb/Bindings/PrincipalHostDefined.h>
#include <LibWeb/Bindings/WrapperWorld.h>
#include <LibWeb/Customization/ScriptWorld.h>
#include <LibWeb/DOM/Document.h>
#include <LibWeb/DOM/EventTarget.h>
#include <LibWeb/DOM/IDLEventListener.h>
#include <LibWeb/HTML/BrowsingContext.h>
#include <LibWeb/HTML/LocalTraversableNavigable.h>
#include <LibWeb/HTML/Scripting/ClassicScript.h>
#include <LibWeb/HTML/Window.h>
#include <LibWeb/Page/Page.h>
#include <LibWeb/Platform/FontPlugin.h>
#include <LibWeb/WebIDL/CallbackType.h>

namespace {

struct TimerCallbackCount : RefCounted<TimerCallbackCount> {
    GC_HOLDS_NO_CELL_EDGES;
    size_t value { 0 };
};

class TestPageClient final : public Web::PageClient {
    GC_CELL(TestPageClient, Web::PageClient);
    GC_DECLARE_ALLOCATOR(TestPageClient);

public:
    TestPageClient()
        : m_palette(Gfx::PaletteImpl::create_with_anonymous_buffer(MUST(Core::AnonymousBuffer::create_with_size(sizeof(Gfx::SystemTheme)))))
    {
    }

    virtual Web::PageId id() const override { return Web::PageId { 1 }; }
    virtual Web::Page& page() override { return *m_page; }
    virtual Web::Page const& page() const override { return *m_page; }
    virtual bool is_connection_open() const override { return true; }
    virtual Gfx::Palette palette() const override { return m_palette; }
    virtual Web::DevicePixelRect screen_rect() const override { return {}; }
    virtual double zoom_level() const override { return 1; }
    virtual double device_pixel_ratio() const override { return 1; }
    virtual double device_pixels_per_css_pixel() const override { return 1; }
    virtual Web::CSS::PreferredColorScheme preferred_color_scheme() const override { return Web::CSS::PreferredColorScheme::Auto; }
    virtual Web::CSS::PreferredContrast preferred_contrast() const override { return Web::CSS::PreferredContrast::Auto; }
    virtual Web::CSS::PreferredMotion preferred_motion() const override { return Web::CSS::PreferredMotion::NoPreference; }
    virtual size_t screen_count() const override { return 1; }
    virtual Queue<Web::QueuedInputEvent>& input_event_queue() override { VERIFY_NOT_REACHED(); }
    virtual void report_finished_handling_input_event(Web::PageId, u64, Web::EventResult) override { }
    virtual Web::HTML::CrossProcessId allocate_cross_process_id() override { return { 1, m_next_cross_process_id++ }; }
    virtual void request_frame() override { }
    virtual void request_file(Web::FileRequest) override { }
    virtual bool is_headless() const override { return true; }
    virtual void visit_edges(Visitor& visitor) override
    {
        Base::visit_edges(visitor);
        visitor.visit(m_page);
    }

    Gfx::Palette m_palette;
    GC::Ptr<Web::Page> m_page;
    u64 m_next_cross_process_id { 1 };
};

GC_DEFINE_ALLOCATOR(TestPageClient);

static GC::Ref<Web::DOM::Document> create_active_document(GC::Ref<TestPageClient> client)
{
    auto page = Web::Page::create(client);
    client->m_page = page.ptr();
    auto traversable = Web::HTML::LocalTraversableNavigable::create_a_new_top_level_traversable(page, nullptr, {});
    page->set_top_level_traversable(traversable);
    return *traversable->active_document();
}

template<typename Predicate>
static bool wait_until(Core::EventLoop& loop, Predicate&& predicate)
{
    bool timed_out = false;
    auto timeout = Core::Timer::create_single_shot(AK::Duration::from_seconds(2), [&] { timed_out = true; });
    timeout->start();
    loop.spin_until([&] { return timed_out || predicate(); });
    timeout->stop();
    return !timed_out && predicate();
}

}

TEST_CASE(isolated_timer_strings_functions_and_detachment)
{
    Core::EventLoop loop;
    Web::Platform::FontPlugin font_plugin(false);
    Web::Platform::FontPlugin::install(font_plugin);
    auto internals_were_exposed = Web::HTML::Window::is_internals_object_exposed();
    Web::HTML::Window::set_internals_object_exposed(true);
    auto reset_internals_exposure = ScopeGuard([&] { Web::HTML::Window::set_internals_object_exposed(internals_were_exposed); });
    auto bootstrap_realm = Web::Bindings::create_a_principal_javascript_realm();
    auto& vm = Web::Bindings::main_thread_vm();
    auto client = vm.heap().allocate<TestPageClient>();
    auto document = create_active_document(client);
    auto& bootstrap_settings = Web::Bindings::principal_host_defined_environment_settings_object(*bootstrap_realm);
    EXPECT(vm.pop_execution_context() == &bootstrap_settings.realm_execution_context());
    EXPECT(vm.execution_context_stack().is_empty());
    auto root = GC::Ref { *document->document_element() };

    auto created_world = Web::Customization::ScriptWorld::create(*document);
    VERIFY(!created_world.is_exception());
    auto world = created_world.release_value();
    auto isolated_timers = world->run("let timerLexical = 'isolated'; setTimeout(\"document.documentElement.setAttribute('data-string-world', typeof timerLexical)\", 0); setTimeout(function() { document.documentElement.setAttribute('data-function-world', typeof timerLexical + ':' + (this === window)); }, 0);"_utf16);
    VERIFY(!isolated_timers.is_error());
    VERIFY(isolated_timers.value().type() != JS::Completion::Type::Throw);

    auto main_script = Web::HTML::ClassicScript::create(ByteString { "principal-timer-test.js"sv },
        "window.setTimeout(\"document.documentElement.setAttribute('data-principal-timer', 'main')\", 0);"_utf16,
        document->relevant_settings_object(), document->base_url());
    auto main_completion = main_script->run_and_rethrow_errors();
    EXPECT(main_completion.type() != JS::Completion::Type::Throw);

    auto timer_values_ready = [&] {
        auto string_value = root->get_attribute("data-string-world"_utf16_fly_string);
        auto function_value = root->get_attribute("data-function-world"_utf16_fly_string);
        auto principal_value = root->get_attribute("data-principal-timer"_utf16_fly_string);
        return string_value.has_value() && function_value.has_value() && principal_value.has_value();
    };
    EXPECT(wait_until(loop, timer_values_ready));
    auto string_world_value = root->get_attribute("data-string-world"_utf16_fly_string);
    auto function_world_value = root->get_attribute("data-function-world"_utf16_fly_string);
    auto principal_timer_value = root->get_attribute("data-principal-timer"_utf16_fly_string);
    EXPECT(string_world_value.has_value());
    EXPECT(function_world_value.has_value());
    EXPECT(principal_timer_value.has_value());
    if (string_world_value.has_value())
        EXPECT_EQ(string_world_value.value(), "string"_utf16);
    if (function_world_value.has_value())
        EXPECT_EQ(function_world_value.value(), "string:true"_utf16);
    if (principal_timer_value.has_value())
        EXPECT_EQ(principal_timer_value.value(), "main"_utf16);

    auto interval_world_result = Web::Customization::ScriptWorld::create(*document);
    VERIFY(!interval_world_result.is_exception());
    auto interval_world = interval_world_result.release_value();
    auto interval_start = interval_world->run("let intervalRuns = 0; setInterval(() => { ++intervalRuns; document.documentElement.setAttribute('data-interval-runs', String(intervalRuns)); }, 50);"_utf16);
    VERIFY(!interval_start.is_error());
    VERIFY(interval_start.value().type() != JS::Completion::Type::Throw);
    EXPECT(wait_until(loop, [&] { return root->get_attribute("data-interval-runs"_utf16_fly_string).has_value(); }));
    auto initial_interval_value = root->get_attribute("data-interval-runs"_utf16_fly_string);
    EXPECT(initial_interval_value.has_value());
    if (initial_interval_value.has_value())
        EXPECT_EQ(initial_interval_value.value(), "1"_utf16);
    auto page_timer_setup = Web::HTML::ClassicScript::create(ByteString { "principal-long-timer.js"sv },
        "window.__timerCountBeforeDetachedWorld = internals.activeTimerCount(window); window.__survivingPageTimer = window.setTimeout(() => {}, 60000); window.__timerCountBeforeDetachedWorld = internals.activeTimerCount(window);"_utf16,
        document->relevant_settings_object(), document->base_url());
    auto page_timer_setup_completion = page_timer_setup->run_and_rethrow_errors();
    EXPECT(page_timer_setup_completion.type() != JS::Completion::Type::Throw);

    auto detached_world_result = Web::Customization::ScriptWorld::create(*document);
    VERIFY(!detached_world_result.is_exception());
    auto detached_world = detached_world_result.release_value();
    auto pending_timers = detached_world->run("setTimeout(() => document.documentElement.setAttribute('data-detached-function', 'ran'), 60000); setInterval(\"document.documentElement.setAttribute('data-detached-string', 'ran')\", 60000);"_utf16);
    VERIFY(!pending_timers.is_error());
    VERIFY(pending_timers.value().type() != JS::Completion::Type::Throw);
    auto pending_world_timers_count = Web::HTML::ClassicScript::create(ByteString { "inspect-pending-world-timers.js"sv },
        "document.documentElement.setAttribute('data-world-timers-pending', String(internals.activeTimerCount(window) === window.__timerCountBeforeDetachedWorld + 2));"_utf16,
        document->relevant_settings_object(), document->base_url());
    auto pending_world_timers_count_completion = pending_world_timers_count->run_and_rethrow_errors();
    EXPECT(pending_world_timers_count_completion.type() != JS::Completion::Type::Throw);
    auto pending_world_timer_count_value = root->get_attribute("data-world-timers-pending"_utf16_fly_string);
    EXPECT(pending_world_timer_count_value.has_value());
    if (pending_world_timer_count_value.has_value())
        EXPECT_EQ(pending_world_timer_count_value.value(), "true"_utf16);

    detached_world->detach();
    auto removed_world_timers_count = Web::HTML::ClassicScript::create(ByteString { "inspect-removed-world-timers.js"sv },
        "document.documentElement.setAttribute('data-world-timers-removed', String(internals.activeTimerCount(window) === window.__timerCountBeforeDetachedWorld));"_utf16,
        document->relevant_settings_object(), document->base_url());
    auto removed_world_timers_count_completion = removed_world_timers_count->run_and_rethrow_errors();
    EXPECT(removed_world_timers_count_completion.type() != JS::Completion::Type::Throw);
    auto removed_world_timer_count_value = root->get_attribute("data-world-timers-removed"_utf16_fly_string);
    EXPECT(removed_world_timer_count_value.has_value());
    if (removed_world_timer_count_value.has_value())
        EXPECT_EQ(removed_world_timer_count_value.value(), "true"_utf16);

    EXPECT(wait_until(loop, [&] {
        auto value = root->get_attribute("data-interval-runs"_utf16_fly_string);
        return value.has_value() && value.value() != "1"_utf16;
    }));

    bool let_timers_elapse = false;
    auto elapsed = Core::Timer::create_single_shot(AK::Duration::from_milliseconds(160), [&] { let_timers_elapse = true; });
    elapsed->start();
    loop.spin_until([&] { return let_timers_elapse; });
    EXPECT(!root->get_attribute("data-detached-function"_utf16_fly_string).has_value());
    EXPECT(!root->get_attribute("data-detached-string"_utf16_fly_string).has_value());
    auto post_detach_interval_value = root->get_attribute("data-interval-runs"_utf16_fly_string);
    EXPECT(post_detach_interval_value.has_value());
    if (post_detach_interval_value.has_value())
        EXPECT(post_detach_interval_value.value() != "1"_utf16);
    interval_world->detach();
    auto cleanup_page_timer = Web::HTML::ClassicScript::create(ByteString { "clear-principal-long-timer.js"sv },
        "clearTimeout(window.__survivingPageTimer);"_utf16,
        document->relevant_settings_object(), document->base_url());
    EXPECT(cleanup_page_timer->run_and_rethrow_errors().type() != JS::Completion::Type::Throw);

    auto self_detaching_world_result = Web::Customization::ScriptWorld::create(*document);
    VERIFY(!self_detaching_world_result.is_exception());
    IGNORE_USE_IN_ESCAPING_LAMBDA auto self_detaching_world = self_detaching_world_result.release_value();
    auto& principal_realm = document->window()->principal_realm();
    IGNORE_USE_IN_ESCAPING_LAMBDA auto detach_event_count = make_ref_counted<TimerCallbackCount>();
    auto detach_listener_function = JS::NativeFunction::create(principal_realm,
        GC::create_function(GC::Heap::the(), GC::captures(detach_event_count, self_detaching_world), [](auto& detach_event_count, auto& self_detaching_world, JS::VM&) -> JS::ThrowCompletionOr<JS::Value> {
            ++detach_event_count->value;
            self_detaching_world->detach();
            return JS::js_undefined(); }),
        0, "detach-isolated-world"_utf16_fly_string, GC::Ptr<JS::Realm> { &principal_realm });
    auto& principal_settings = document->relevant_settings_object();
    auto detach_callback = GC::Heap::the().allocate<Web::WebIDL::CallbackType>(*detach_listener_function, principal_settings);
    auto detach_listener = Web::DOM::IDLEventListener::create(*detach_callback);
    document->add_event_listener("timer-detach-world"_utf16_fly_string, detach_listener, {});
    auto self_detach_interval = self_detaching_world->run("let detachIntervalCount = 0; setInterval(() => { ++detachIntervalCount; document.documentElement.setAttribute('data-self-detach-count', String(detachIntervalCount)); document.dispatchEvent(new Event('timer-detach-world')); }, 10);"_utf16);
    VERIFY(!self_detach_interval.is_error());
    VERIFY(self_detach_interval.value().type() != JS::Completion::Type::Throw);
    EXPECT(wait_until(loop, [&] { return root->get_attribute("data-self-detach-count"_utf16_fly_string).has_value(); }));
    EXPECT(self_detaching_world->is_detached());
    EXPECT_EQ(detach_event_count->value, 1uz);

    bool allow_repeating_interval_to_fire = false;
    auto self_detach_settle = Core::Timer::create_single_shot(AK::Duration::from_milliseconds(160), [&] { allow_repeating_interval_to_fire = true; });
    self_detach_settle->start();
    loop.spin_until([&] { return allow_repeating_interval_to_fire; });
    auto self_detach_count = root->get_attribute("data-self-detach-count"_utf16_fly_string);
    EXPECT(self_detach_count.has_value());
    if (self_detach_count.has_value())
        EXPECT_EQ(self_detach_count.value(), "1"_utf16);

    IGNORE_USE_IN_ESCAPING_LAMBDA auto callback_wrapper_world = vm.heap().allocate<Web::Bindings::WrapperWorld>(Web::Bindings::WrapperWorld::Type::Extension);
    auto callback_execution_context = Web::Bindings::create_a_new_javascript_realm(Web::HTML::CrossOriginIsolationMode::None, *document->window(), document->browsing_context(), callback_wrapper_world);
    auto& callback_realm = *callback_execution_context->realm();
    callback_realm.set_host_defined(vm.heap().allocate<Web::Bindings::HostDefined>(*callback_wrapper_world, principal_realm));
    Web::Bindings::cache_global_object_wrapper(callback_realm);
    IGNORE_USE_IN_ESCAPING_LAMBDA auto cross_world_interval_calls = make_ref_counted<TimerCallbackCount>();
    auto extension_timer_function = JS::NativeFunction::create(callback_realm,
        GC::create_function(GC::Heap::the(), GC::captures(cross_world_interval_calls, callback_wrapper_world, callback_realm), [](auto& cross_world_interval_calls, auto& callback_wrapper_world, auto& callback_realm, JS::VM& callback_vm) -> JS::ThrowCompletionOr<JS::Value> {
            ++cross_world_interval_calls->value;
            EXPECT(callback_vm.this_value().is_object());
            EXPECT(&callback_vm.this_value().as_object().shape().realm() == &callback_realm);
            callback_wrapper_world->detach();
            return JS::js_undefined(); }),
        0, "detach-callback-world"_utf16_fly_string, GC::Ptr<JS::Realm> { &callback_realm });
    auto& document_settings = document->relevant_settings_object();
    auto callback_context = GC::Heap::the().allocate<Web::WebIDL::CallbackType>(*extension_timer_function, document_settings);
    vm.push_execution_context(document_settings.realm_execution_context());
    {
        auto pop_execution_context = ScopeGuard([&] {
            VERIFY(vm.pop_execution_context() == &document_settings.realm_execution_context());
        });
        Web::HTML::TimerHandler timer_handler { Utf16String {} };
        timer_handler.set<GC::Ref<Web::WebIDL::CallbackType>>(move(callback_context));
        auto cross_world_interval = document->window()->set_interval(move(timer_handler), 50, {});
        VERIFY(!cross_world_interval.is_exception());
    }
    EXPECT(wait_until(loop, [&] { return cross_world_interval_calls->value > 0; }));
    EXPECT(callback_wrapper_world->is_detached());

    bool principal_owner_interval_has_elapsed = false;
    auto principal_owner_settle = Core::Timer::create_single_shot(AK::Duration::from_milliseconds(160), [&] { principal_owner_interval_has_elapsed = true; });
    principal_owner_settle->start();
    loop.spin_until([&] { return principal_owner_interval_has_elapsed; });
    EXPECT_EQ(cross_world_interval_calls->value, 1uz);

    world->detach();
    EXPECT(vm.execution_context_stack().is_empty());
}
