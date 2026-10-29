/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/ScopeGuard.h>
#include <LibCore/EventLoop.h>
#include <LibGC/CellAllocator.h>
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
    virtual Web::PageId id() const override { return Web::PageId { 1 }; }
    virtual Web::Page& page() override { return *m_page; }
    virtual Web::Page const& page() const override { return *m_page; }
    virtual bool is_connection_open() const override { return true; }
    virtual Gfx::Palette palette() const override { VERIFY_NOT_REACHED(); }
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

    GC::Ptr<Web::Page> m_page;
    GC::Ptr<Web::DOM::Document> m_last_document;
    GC::Ptr<Web::Customization::DocumentScriptRuntime> m_runtime;
    Vector<Web::Customization::DocumentScriptDescriptor> m_descriptors;
    bool m_nested_end_rejected { false };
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
    auto function = JS::NativeFunction::create(realm, [](JS::VM&) {
        if (s_reentrant_test_client && s_reentrant_test_client->m_runtime) {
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
    client->m_descriptors.append(descriptor("idle-revoked"sv, "document.appendChild(document.createComment('REVOKED'));"sv, Web::Customization::DocumentScriptRunStage::Idle, 0));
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
    EXPECT(client->m_nested_end_rejected);
    EXPECT_EQ(client->m_runtime->diagnostics().size(), 1u);
    EXPECT_EQ(client->m_runtime->diagnostics()[0].code, "script-threw"sv);
    EXPECT(!has_comment(*document, "D"sv));
    EXPECT(client->m_runtime->run_stage(Web::Customization::DocumentScriptRunStage::Idle).is_error());

    MUST(client->m_runtime->run_stage(Web::Customization::DocumentScriptRunStage::Start));
    EXPECT_EQ(count_comment(*document, "A"sv), 1u);
    EXPECT_EQ(count_comment(*document, "B"sv), 1u);
    EXPECT_EQ(count_comment(*document, "C"sv), 1u);
    EXPECT(client->m_runtime->diagnostics().size() == 1);

    MUST(client->m_runtime->run_stage(Web::Customization::DocumentScriptRunStage::End));
    EXPECT(has_comment(*document, "D"sv));
    client->m_runtime->revoke_installation("idle-revoked"sv);
    MUST(client->m_runtime->run_stage(Web::Customization::DocumentScriptRunStage::Idle));
    EXPECT(!has_comment(*document, "REVOKED"sv));
    EXPECT(has_comment(*document, "I"sv));
    EXPECT(!client->m_runtime->run_stage(Web::Customization::DocumentScriptRunStage::Idle).is_error());
    EXPECT_EQ(count_comment(*document, "D"sv), 1u);
    EXPECT_EQ(count_comment(*document, "I"sv), 1u);

    auto principal_check = Web::HTML::ClassicScript::create(ByteString { "runtime-principal-check.js"sv },
        "window.authorSawRuntimeGlobal === false && window.authorSawStartOrder === 'ABC';"_utf16,
        document->relevant_settings_object(), document->base_url());
    auto principal_result = principal_check->run();
    EXPECT(principal_result.type() != JS::Completion::Type::Throw);
    EXPECT(principal_result.value().as_bool());

    client->m_runtime->detach();
    EXPECT(client->m_runtime->is_detached());
    EXPECT(client->m_runtime->run_stage(Web::Customization::DocumentScriptRunStage::Idle).is_error());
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
