/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Find.h>
#include <AK/ScopeGuard.h>
#include <LibCore/AnonymousBuffer.h>
#include <LibCore/EventLoop.h>
#include <LibCore/Timer.h>
#include <LibGC/CellAllocator.h>
#include <LibGfx/Palette.h>
#include <LibGfx/SystemTheme.h>
#include <LibJS/Runtime/NativeFunction.h>
#include <LibJS/Runtime/Realm.h>
#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <LibWeb/Bindings/MainThreadVM.h>
#include <LibWeb/Bindings/PrincipalHostDefined.h>
#include <LibWeb/Customization/DocumentScriptRuntime.h>
#include <LibWeb/DOM/Comment.h>
#include <LibWeb/DOM/Document.h>
#include <LibWeb/DOM/IDLEventListener.h>
#include <LibWeb/HTML/BrowsingContext.h>
#include <LibWeb/HTML/HTMLIFrameElement.h>
#include <LibWeb/HTML/LocalTraversableNavigable.h>
#include <LibWeb/HTML/LocalNavigable.h>
#include <LibWeb/HTML/Parser/HTMLParser.h>
#include <LibWeb/HTML/Scripting/ClassicScript.h>
#include <LibWeb/HTML/Window.h>
#include <LibWeb/Page/Page.h>
#include <LibWeb/Platform/FontPlugin.h>
#include <LibWeb/WebIDL/CallbackType.h>

namespace {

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
        visitor.visit(m_runtime);
        visitor.visit(m_last_document);
    }

    virtual void page_will_parse_document(Web::DOM::Document& document) override
    {
        if (m_last_document.ptr() == &document)
            return;
        m_last_document = document;
        auto created = Web::Customization::DocumentScriptRuntime::create(document, move(m_descriptors));
        VERIFY(!created.is_error());
        m_runtime = created.release_value();
        auto result = m_runtime->run_stage(Web::Customization::DocumentScriptRunStage::Start);
        VERIFY(!result.is_error());
    }

    Gfx::Palette m_palette;
    GC::Ptr<Web::Page> m_page;
    GC::Ptr<Web::DOM::Document> m_last_document;
    GC::Ptr<Web::Customization::DocumentScriptRuntime> m_runtime;
    Vector<Web::Customization::DocumentScriptDescriptor> m_descriptors;
    bool m_nested_end_rejected { false };
    bool m_detach_on_revoke { false };
    size_t m_reentrant_detach_count { 0 };
    u64 m_next_cross_process_id { 1 };
};

GC_DEFINE_ALLOCATOR(TestPageClient);

static void ensure_font_plugin_installed()
{
    static Web::Platform::FontPlugin font_plugin { false };
    static bool font_plugin_installed = false;
    if (font_plugin_installed)
        return;
    Web::Platform::FontPlugin::install(font_plugin);
    font_plugin_installed = true;
}

static TestPageClient* s_reentrant_test_client;

static Web::Customization::DocumentScriptDescriptor descriptor(StringView id, StringView source, Web::Customization::DocumentScriptRunStage stage, i64 order, bool noframes = false)
{
    return {
        .installation_id = MUST(String::from_utf8(id)),
        .revision = 1,
        .source = MUST(String::from_utf8(source)),
        .patterns = { .matches = { "https://runtime.example/*"_string }, .noframes = noframes },
        .stage = stage,
        .order = order,
    };
}

static GC::Ref<Web::DOM::Document> create_active_document(GC::Ref<TestPageClient> client)
{
    auto page = Web::Page::create(client);
    client->m_page = page.ptr();
    auto traversable = Web::HTML::LocalTraversableNavigable::create_a_new_top_level_traversable(page, nullptr, {});
    page->set_top_level_traversable(traversable);
    return *traversable->active_document();
}

static size_t count_comment(Web::DOM::Document& document, StringView comment)
{
    size_t count = 0;
    auto expected = Utf16String::from_utf8(comment);
    for (auto* child = document.first_child(); child; child = child->next_sibling()) {
        if (child->is_comment() && as<Web::DOM::Comment>(*child).data() == expected)
            ++count;
    }
    return count;
}

static bool has_comment(Web::DOM::Document& document, StringView comment)
{
    return count_comment(document, comment) > 0;
}

static GC::Ref<Web::WebIDL::CallbackType> make_reentrant_listener(Web::DOM::Document& document)
{
    auto& realm = document.window()->principal_realm();
    auto function = JS::NativeFunction::create(realm, [](JS::VM&) -> JS::ThrowCompletionOr<JS::Value> {
        if (s_reentrant_test_client && s_reentrant_test_client->m_runtime) {
            if (s_reentrant_test_client->m_detach_on_revoke) {
                // The outer revoke has dropped its entry's world edge before detaching. Drop the
                // fixture's last external runtime edge and re-enter teardown from a DOM callback;
                // revoke_installation() must keep itself alive until its rooted world list drains.
                auto* runtime = s_reentrant_test_client->m_runtime.ptr();
                s_reentrant_test_client->m_runtime = nullptr;
                ++s_reentrant_test_client->m_reentrant_detach_count;
                runtime->detach();
                return JS::js_undefined();
            }
            auto result = s_reentrant_test_client->m_runtime->run_stage(Web::Customization::DocumentScriptRunStage::End);
            s_reentrant_test_client->m_nested_end_rejected = result.is_error();
        }
        return JS::js_undefined(); }, 0, "attempt-reentrant-end-stage"_utf16_fly_string, GC::Ptr<JS::Realm> { &realm });
    return GC::Heap::the().allocate<Web::WebIDL::CallbackType>(*function, document.relevant_settings_object());
}

}

TEST_CASE(document_scheduler_runs_ordered_start_before_author_and_advances_stages_once)
{
    Core::EventLoop event_loop;
    ensure_font_plugin_installed();
    auto principal_realm = Web::Bindings::create_a_principal_javascript_realm();
    auto& vm = Web::Bindings::main_thread_vm();
    auto client = vm.heap().allocate<TestPageClient>();
    auto document = create_active_document(client);
    auto& page = *client->m_page;
    auto& bootstrap_settings = Web::Bindings::principal_host_defined_environment_settings_object(*principal_realm);
    EXPECT(vm.pop_execution_context() == &bootstrap_settings.realm_execution_context());
    EXPECT(vm.execution_context_stack().is_empty());
    document->remove_all_children();
    document->set_url(URL::Parser::basic_parse("https://runtime.example/page"sv).release_value());

    client->m_descriptors.append(descriptor("start-b"sv, "document.appendChild(document.createComment('B'));"sv, Web::Customization::DocumentScriptRunStage::Start, 20));
    client->m_descriptors.append(descriptor("end"sv, "document.appendChild(document.createComment('D'));"sv, Web::Customization::DocumentScriptRunStage::End, 0));
    client->m_descriptors.append(descriptor("start-a"sv, "globalThis.privateRuntimeMarker = 'hidden'; document.appendChild(document.createComment('A')); document.dispatchEvent(new Event('runtime-reentrant'));"sv, Web::Customization::DocumentScriptRunStage::Start, 10));
    client->m_descriptors.append(descriptor("start-c"sv, "document.appendChild(document.createComment('C'));"sv, Web::Customization::DocumentScriptRunStage::Start, 20));
    client->m_descriptors.append(descriptor("throwing-start"sv, "throw new Error('fixture exception');"sv, Web::Customization::DocumentScriptRunStage::Start, 5));
    auto idle_revoked = descriptor("idle-revoked"sv, "document.appendChild(document.createComment('REVOKED'));"sv, Web::Customization::DocumentScriptRunStage::Idle, 0);
    idle_revoked.gm = R"({"data":{"installationIncarnation":"test-incarnation"}})"_string;
    client->m_descriptors.append(move(idle_revoked));
    auto delayed_revoke_target = descriptor("delayed-revoke"sv, "document.appendChild(document.createComment('NEW-GENERATION'));"sv, Web::Customization::DocumentScriptRunStage::Idle, 2);
    delayed_revoke_target.gm = R"({"data":{"installationIncarnation":"new-incarnation"}})"_string;
    client->m_descriptors.append(move(delayed_revoke_target));
    auto inactive_no_grant = descriptor("inactive-no-grant"sv, "setTimeout(() => document.appendChild(document.createComment('INACTIVE-TIMER-RAN')), 0);"sv, Web::Customization::DocumentScriptRunStage::Start, 30);
    inactive_no_grant.gm = R"({"data":{"installationIncarnation":"inactive-incarnation"}})"_string;
    client->m_descriptors.append(move(inactive_no_grant));
    auto reentrant_revoke = descriptor("reentrant-revoke"sv,
        "customElements.define('x-runtime-revoke', class extends HTMLElement { disconnectedCallback() { document.dispatchEvent(new Event('runtime-reentrant')); } }); GM_addElement('x-runtime-revoke', { id: 'runtime-revoke-node' });"sv,
        Web::Customization::DocumentScriptRunStage::Idle, 3);
    reentrant_revoke.gm = R"({"data":{"installationIncarnation":"reentrant-incarnation","grants":["GM_addElement"]}})"_string;
    client->m_descriptors.append(move(reentrant_revoke));
    client->m_descriptors.append(descriptor("idle"sv, "document.appendChild(document.createComment('I'));"sv, Web::Customization::DocumentScriptRunStage::Idle, 1));

    s_reentrant_test_client = client.ptr();
    auto reset_reentrant_client = ScopeGuard([&] { s_reentrant_test_client = nullptr; });
    auto callback = make_reentrant_listener(*document);
    auto listener = Web::DOM::IDLEventListener::create(*callback);
    document->add_event_listener_without_options("runtime-reentrant"_utf16_fly_string, *listener);

    auto parser = Web::HTML::HTMLParser::create_from_byte_string(*document,
        "<!doctype html><script>window.authorSawRuntimeGlobal = typeof privateRuntimeMarker !== 'undefined'; window.authorSawStartOrder = ''; for (let i = 0; i < document.childNodes.length; ++i) { const node = document.childNodes[i]; if (node.nodeType === 8) window.authorSawStartOrder += node.data; } if (window.authorSawRuntimeGlobal || window.authorSawStartOrder !== 'ABC') throw new Error('document-start scheduler ordering/isolation failed');</script>"sv,
        Web::HTML::ParserScriptingMode::Normal, "UTF-8"sv);
    parser->run_until_completion();

    VERIFY(client->m_runtime);
    // Keep a second page with the same installation/incarnation alive. Revocation for the first
    // page must not cross the Page boundary.
    auto second_client = vm.heap().allocate<TestPageClient>();
    auto second_page_descriptor = descriptor("inactive-no-grant"sv, "document.appendChild(document.createComment('SECOND-PAGE'));"sv, Web::Customization::DocumentScriptRunStage::Idle, 0);
    second_page_descriptor.gm = R"({"data":{"installationIncarnation":"inactive-incarnation"}})"_string;
    second_client->m_descriptors.append(move(second_page_descriptor));
    auto second_document = create_active_document(second_client);
    second_document->remove_all_children();
    second_document->set_url(URL::Parser::basic_parse("https://runtime.example/second"sv).release_value());
    auto second_parser = Web::HTML::HTMLParser::create_from_byte_string(*second_document, "<!doctype html><p>second page</p>"sv, Web::HTML::ParserScriptingMode::Normal, "UTF-8"sv);
    second_parser->run_until_completion();
    VERIFY(second_client->m_runtime);

    EXPECT(client->m_nested_end_rejected);
    auto diagnostics = client->m_runtime->diagnostics();
    EXPECT_EQ(diagnostics.size(), 5u);
    auto thrown_start = AK::find_if(diagnostics.begin(), diagnostics.end(), [](auto const& diagnostic) {
        return diagnostic.installation_id == "throwing-start"sv;
    });
    VERIFY(thrown_start != diagnostics.end());
    EXPECT_EQ(thrown_start->revision, 1u);
    EXPECT_EQ(thrown_start->code, "script-threw"sv);
    auto inactive_no_grant_start = AK::find_if(diagnostics.begin(), diagnostics.end(), [](auto const& diagnostic) {
        return diagnostic.installation_id == "inactive-no-grant"sv;
    });
    VERIFY(inactive_no_grant_start != diagnostics.end());
    EXPECT_EQ(inactive_no_grant_start->code, "script-ran"sv);
    for (auto id : { "start-a"sv, "start-b"sv, "start-c"sv }) {
        auto successful_start = AK::find_if(diagnostics.begin(), diagnostics.end(), [&](auto const& diagnostic) {
            return diagnostic.installation_id == id;
        });
        VERIFY(successful_start != diagnostics.end());
        EXPECT_EQ(successful_start->code, "script-ran"sv);
    }
    EXPECT(!has_comment(*document, "D"sv));
    EXPECT(client->m_runtime->run_stage(Web::Customization::DocumentScriptRunStage::Idle).is_error());
    client->m_runtime->revoke_installation("delayed-revoke"sv, "old-incarnation"sv);

    MUST(client->m_runtime->run_stage(Web::Customization::DocumentScriptRunStage::Start));
    EXPECT_EQ(count_comment(*document, "A"sv), 1u);
    EXPECT_EQ(count_comment(*document, "B"sv), 1u);
    EXPECT_EQ(count_comment(*document, "C"sv), 1u);
    EXPECT_EQ(client->m_runtime->diagnostics().size(), 5u);

    MUST(client->m_runtime->run_stage(Web::Customization::DocumentScriptRunStage::End));
    EXPECT(has_comment(*document, "D"sv));
    auto navigable = document->navigable();
    VERIFY(navigable);
    auto inactive_replacement = Web::DOM::Document::create(page, *document->window());
    navigable->set_active_document(inactive_replacement);
    EXPECT(!document->is_fully_active());
    auto retained_documents = Web::HTML::main_thread_event_loop().documents_in_this_event_loop_matching([&](auto& candidate) {
        return &candidate.page() == &page;
    });
    bool found_retained_document = false;
    for (auto& retained_document : retained_documents) {
        if (retained_document.ptr() != document.ptr())
            continue;
        found_retained_document = true;
    }
    EXPECT(found_retained_document);

    // This test client owns the runtime directly instead of installing it on Document, so revoke
    // the fixture runtime itself. Reactivate before pumping the event loop: the platform idle
    // scheduler can otherwise attempt callbacks for the inactive document while processing the
    // test timer. Waiting after reactivation still gives the revoked timer its full opportunity
    // to fire, without asking the runtime to execute in an invalid document state.
    client->m_runtime->revoke_installation("idle-revoked"sv, "test-incarnation"sv);
    client->m_runtime->revoke_installation("inactive-no-grant"sv, "inactive-incarnation"sv);
    navigable->set_active_document(document);
    bool timer_wait_finished = false;
    auto timer_wait = Core::Timer::create_single_shot(AK::Duration::from_milliseconds(50), [&] { timer_wait_finished = true; });
    timer_wait->start();
    event_loop.spin_until([&] { return timer_wait_finished; });
    EXPECT(!has_comment(*document, "INACTIVE-TIMER-RAN"sv));

    MUST(client->m_runtime->run_stage(Web::Customization::DocumentScriptRunStage::Idle));
    EXPECT(!has_comment(*document, "REVOKED"sv));
    EXPECT(has_comment(*document, "I"sv));
    EXPECT(has_comment(*document, "NEW-GENERATION"sv));
    EXPECT(!client->m_runtime->run_stage(Web::Customization::DocumentScriptRunStage::Idle).is_error());
    EXPECT_EQ(count_comment(*document, "D"sv), 1u);
    EXPECT_EQ(count_comment(*document, "I"sv), 1u);
    // The client-owned runtime does not receive the Document scheduler's End-stage callback.
    MUST(second_client->m_runtime->run_stage(Web::Customization::DocumentScriptRunStage::Start));
    MUST(second_client->m_runtime->run_stage(Web::Customization::DocumentScriptRunStage::End));
    MUST(second_client->m_runtime->run_stage(Web::Customization::DocumentScriptRunStage::Idle));
    EXPECT(has_comment(*second_document, "SECOND-PAGE"sv));

    auto principal_check = Web::HTML::ClassicScript::create(ByteString { "runtime-principal-check.js"sv },
        "window.authorSawRuntimeGlobal === false && window.authorSawStartOrder === 'ABC';"_utf16,
        document->relevant_settings_object(), document->base_url());
    auto principal_result = principal_check->run();
    EXPECT(principal_result.type() != JS::Completion::Type::Throw);
    EXPECT(principal_result.value().as_bool());

    client->m_detach_on_revoke = true;
    client->m_runtime->revoke_installation("reentrant-revoke"sv, "reentrant-incarnation"sv);
    EXPECT(!client->m_runtime);
    EXPECT_EQ(client->m_reentrant_detach_count, 1u);
    (void)event_loop;
}

TEST_CASE(document_script_activity_records_success_and_url_nonmatch)
{
    Core::EventLoop event_loop;
    ensure_font_plugin_installed();
    auto principal_realm = Web::Bindings::create_a_principal_javascript_realm();
    auto& vm = Web::Bindings::main_thread_vm();
    auto client = vm.heap().allocate<TestPageClient>();
    auto document = create_active_document(client);
    auto& bootstrap_settings = Web::Bindings::principal_host_defined_environment_settings_object(*principal_realm);
    EXPECT(vm.pop_execution_context() == &bootstrap_settings.realm_execution_context());
    document->remove_all_children();
    document->set_url(URL::Parser::basic_parse("https://runtime.example/activity"sv).release_value());

    client->m_descriptors.append(descriptor("activity-ran"sv, "document.appendChild(document.createComment('MATCHED'))"sv, Web::Customization::DocumentScriptRunStage::Start, 0));
    auto unmatched = descriptor("activity-unmatched"sv, "document.appendChild(document.createComment('UNMATCHED'))"sv, Web::Customization::DocumentScriptRunStage::Start, 1);
    unmatched.patterns.matches = { "https://other.example/*"_string };
    client->m_descriptors.append(move(unmatched));

    auto parser = Web::HTML::HTMLParser::create_from_byte_string(*document, "<!doctype html><p>activity</p>"sv, Web::HTML::ParserScriptingMode::Normal, "UTF-8"sv);
    parser->run_until_completion();
    VERIFY(client->m_runtime);
    EXPECT(has_comment(*document, "MATCHED"sv));
    EXPECT(!has_comment(*document, "UNMATCHED"sv));

    auto diagnostics = client->m_runtime->diagnostics();
    auto ran = AK::find_if(diagnostics.begin(), diagnostics.end(), [](auto const& diagnostic) { return diagnostic.installation_id == "activity-ran"sv; });
    auto unmatched_result = AK::find_if(diagnostics.begin(), diagnostics.end(), [](auto const& diagnostic) { return diagnostic.installation_id == "activity-unmatched"sv; });
    VERIFY(ran != diagnostics.end());
    VERIFY(unmatched_result != diagnostics.end());
    EXPECT_EQ(ran->code, "script-ran"sv);
    EXPECT_EQ(unmatched_result->code, "script-not-matched"sv);
    (void)event_loop;
}

TEST_CASE(document_scheduler_rejects_invalid_configuration_without_partial_acceptance)
{
    Core::EventLoop event_loop;
    ensure_font_plugin_installed();
    auto principal_realm = Web::Bindings::create_a_principal_javascript_realm();
    auto& vm = Web::Bindings::main_thread_vm();
    auto client = vm.heap().allocate<TestPageClient>();
    auto document = create_active_document(client);
    auto& bootstrap_settings = Web::Bindings::principal_host_defined_environment_settings_object(*principal_realm);
    EXPECT(vm.pop_execution_context() == &bootstrap_settings.realm_execution_context());
    EXPECT(vm.execution_context_stack().is_empty());

    Vector<Web::Customization::DocumentScriptDescriptor> duplicate_ids;
    duplicate_ids.append(descriptor("duplicate"sv, "globalThis.shouldNotRun = true;"sv, Web::Customization::DocumentScriptRunStage::Start, 0));
    duplicate_ids.append(descriptor("duplicate"sv, "globalThis.shouldNotRun = true;"sv, Web::Customization::DocumentScriptRunStage::End, 0));
    EXPECT(Web::Customization::DocumentScriptRuntime::create(*document, move(duplicate_ids)).is_error());

    Vector<Web::Customization::DocumentScriptDescriptor> invalid_matcher;
    invalid_matcher.append(descriptor("valid"sv, "globalThis.shouldNotRun = true;"sv, Web::Customization::DocumentScriptRunStage::Start, 0));
    auto invalid = descriptor("invalid"sv, "globalThis.shouldNotRun = true;"sv, Web::Customization::DocumentScriptRunStage::Start, 1);
    invalid.patterns.matches = { "https://*invalid/*"_string };
    invalid_matcher.append(move(invalid));
    EXPECT(Web::Customization::DocumentScriptRuntime::create(*document, move(invalid_matcher)).is_error());

    Vector<Web::Customization::DocumentScriptDescriptor> too_many;
    for (size_t i = 0; i <= Web::Customization::DocumentScriptRuntime::maximum_descriptors; ++i)
        too_many.append(descriptor(MUST(String::formatted("script-{}", i)), "1;"sv, Web::Customization::DocumentScriptRunStage::Start, static_cast<i64>(i)));
    EXPECT(Web::Customization::DocumentScriptRuntime::create(*document, move(too_many)).is_error());

    StringBuilder too_large_source;
    too_large_source.append_repeated('x', Web::Customization::DocumentScriptRuntime::maximum_source_bytes + 1);
    auto too_large_string = MUST(too_large_source.to_string());
    Vector<Web::Customization::DocumentScriptDescriptor> too_large;
    too_large.append(descriptor("large"sv, too_large_string.bytes_as_string_view(), Web::Customization::DocumentScriptRunStage::Start, 0));
    EXPECT(Web::Customization::DocumentScriptRuntime::create(*document, move(too_large)).is_error());
    (void)event_loop;
}

TEST_CASE(document_scheduler_uses_native_child_frame_context_for_noframes)
{
    Core::EventLoop event_loop;
    ensure_font_plugin_installed();
    auto principal_realm = Web::Bindings::create_a_principal_javascript_realm();
    auto& vm = Web::Bindings::main_thread_vm();
    auto client = vm.heap().allocate<TestPageClient>();
    auto document = create_active_document(client);
    auto& bootstrap_settings = Web::Bindings::principal_host_defined_environment_settings_object(*principal_realm);
    EXPECT(vm.pop_execution_context() == &bootstrap_settings.realm_execution_context());
    EXPECT(vm.execution_context_stack().is_empty());

    auto iframe_element = document->create_element("iframe"_utf16_fly_string, Web::Bindings::ElementCreationOptions {}).release_value();
    auto& iframe = as<Web::HTML::HTMLIFrameElement>(*iframe_element);
    MUST(document->body()->append_child(iframe));
    auto child_navigable = iframe.content_navigable();
    VERIFY(child_navigable);
    auto child_document = as<Web::HTML::LocalNavigable>(*child_navigable).active_document();
    VERIFY(child_document);
    child_document->set_url(URL::Parser::basic_parse("https://runtime.example/frame"sv).release_value());

    Vector<Web::Customization::DocumentScriptDescriptor> frame_descriptors;
    frame_descriptors.append(descriptor("no-frames"sv, "document.appendChild(document.createComment('NOFRAMES'));"sv, Web::Customization::DocumentScriptRunStage::Start, 0, true));
    frame_descriptors.append(descriptor("frame-allowed"sv, "document.appendChild(document.createComment('FRAME'));"sv, Web::Customization::DocumentScriptRunStage::Start, 1));
    auto runtime = MUST(Web::Customization::DocumentScriptRuntime::create(*child_document, move(frame_descriptors)));
    MUST(runtime->run_stage(Web::Customization::DocumentScriptRunStage::Start));
    EXPECT(!has_comment(*child_document, "NOFRAMES"sv));
    EXPECT(has_comment(*child_document, "FRAME"sv));
    runtime->detach();
    (void)event_loop;
}
