/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/ScopeGuard.h>
#include <LibCore/AnonymousBuffer.h>
#include <LibCore/EventLoop.h>
#include <LibCore/Timer.h>
#include <LibGC/CellAllocator.h>
#include <LibGfx/Palette.h>
#include <LibGfx/SystemTheme.h>
#include <LibJS/Runtime/Realm.h>
#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <LibWeb/Bindings/MainThreadVM.h>
#include <LibWeb/Bindings/PrincipalHostDefined.h>
#include <LibWeb/DOM/Comment.h>
#include <LibWeb/DOM/Document.h>
#include <LibWeb/DOM/DocumentLoadEventDelayer.h>
#include <LibWeb/HTML/BrowsingContext.h>
#include <LibWeb/HTML/LocalTraversableNavigable.h>
#include <LibWeb/HTML/Parser/HTMLParser.h>
#include <LibWeb/HTML/Scripting/ClassicScript.h>
#include <LibWeb/Page/Page.h>
#include <LibWeb/Platform/FontPlugin.h>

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
    }

    virtual Vector<Web::Customization::WireDocumentScriptDescriptor> document_script_descriptors_for_document(Web::DOM::Document& document) override
    {
        ++m_snapshot_requests;
        m_last_document = &document;
        return m_descriptors;
    }

    virtual void customization_apply_user_styles(Web::DOM::Document& document) override
    {
        ++m_style_apply_requests;
        m_last_applied_style_generation = m_style_snapshot_generation;
        if (m_reenter_style_hook) {
            m_reenter_style_hook = false;
            document.start_customization_scripts();
        }
    }

    Gfx::Palette m_palette;
    GC::Ptr<Web::Page> m_page;
    GC::Ptr<Web::DOM::Document> m_last_document;
    Vector<Web::Customization::WireDocumentScriptDescriptor> m_descriptors;
    size_t m_snapshot_requests { 0 };
    size_t m_style_apply_requests { 0 };
    u64 m_style_snapshot_generation { 1 };
    u64 m_last_applied_style_generation { 0 };
    bool m_reenter_style_hook { false };
    u64 m_next_cross_process_id { 1 };
};

GC_DEFINE_ALLOCATOR(TestPageClient);

static void ensure_font_plugin_installed()
{
    static Web::Platform::FontPlugin font_plugin { false };
    static bool installed = false;
    if (installed)
        return;
    Web::Platform::FontPlugin::install(font_plugin);
    installed = true;
}

static Web::Customization::WireDocumentScriptDescriptor descriptor(StringView id, StringView source, Web::Customization::WireDocumentScriptRunStage stage)
{
    return {
        .installation_id = MUST(String::from_utf8(id)),
        .revision = 1,
        .source = MUST(String::from_utf8(source)),
        .patterns = { .matches = { "https://runtime.example/*"_string } },
        .stage = stage,
        .order = 0,
    };
}

static GC::Ref<Web::DOM::Document> create_document(GC::Ref<TestPageClient> client)
{
    auto page = Web::Page::create(client);
    client->m_page = page.ptr();
    auto traversable = Web::HTML::LocalTraversableNavigable::create_a_new_top_level_traversable(page, nullptr, {});
    page->set_top_level_traversable(traversable);
    auto document = GC::Ref { *traversable->active_document() };
    document->remove_all_children();
    document->set_url(URL::Parser::basic_parse("https://runtime.example/page"sv).release_value());
    document->set_is_initial_about_blank(false);
    return document;
}

static size_t count_comment(Web::DOM::Document& document, StringView text)
{
    auto expected = Utf16String::from_utf8(text);
    size_t count = 0;
    for (auto* child = document.first_child(); child; child = child->next_sibling()) {
        if (child->is_comment() && as<Web::DOM::Comment>(*child).data() == expected)
            ++count;
    }
    return count;
}

template<typename Predicate>
static bool wait_until(Core::EventLoop& loop, Predicate&& predicate)
{
    bool timed_out = false;
    auto timeout = Core::Timer::create_single_shot(AK::Duration::from_seconds(3), [&] { timed_out = true; });
    timeout->start();
    loop.spin_until([&] { return timed_out || predicate(); });
    timeout->stop();
    return !timed_out && predicate();
}

}

TEST_CASE(document_lifecycle_runs_start_before_author_end_before_dcl_and_idle_before_delayed_load)
{
    Core::EventLoop event_loop;
    ensure_font_plugin_installed();
    auto bootstrap_realm = Web::Bindings::create_a_principal_javascript_realm();
    auto& vm = Web::Bindings::main_thread_vm();
    auto client = vm.heap().allocate<TestPageClient>();
    client->m_reenter_style_hook = true;
    auto document = create_document(client);
    auto& bootstrap_settings = Web::Bindings::principal_host_defined_environment_settings_object(*bootstrap_realm);
    EXPECT(vm.pop_execution_context() == &bootstrap_settings.realm_execution_context());
    EXPECT(vm.execution_context_stack().is_empty());

    client->m_descriptors.append(descriptor("start"sv, "globalThis.privateStart = true; document.appendChild(document.createComment('S'));"sv, Web::Customization::WireDocumentScriptRunStage::Start));
    client->m_descriptors.append(descriptor("end"sv, "document.appendChild(document.createComment('E'));"sv, Web::Customization::WireDocumentScriptRunStage::End));
    client->m_descriptors.append(descriptor("idle"sv, "if (!document.documentElement || !document.documentElement.dataset.dclSeen) throw new Error('idle ran before DCL'); document.appendChild(document.createComment('I'));"sv, Web::Customization::WireDocumentScriptRunStage::Idle));

    Web::DOM::DocumentLoadEventDelayer load_delayer(*document);
    auto parser = Web::HTML::HTMLParser::create_from_byte_string(*document,
        "<script>if (typeof privateStart !== 'undefined') throw new Error('start global leaked'); let sawStart = false; for (let i = 0; i < document.childNodes.length; ++i) if (document.childNodes[i].nodeType === 8 && document.childNodes[i].data === 'S') sawStart = true; if (!sawStart) throw new Error('start did not precede author script'); document.addEventListener('DOMContentLoaded', () => { document.documentElement.dataset.dclSeen = 'yes'; document.appendChild(document.createComment('C')); }); document.appendChild(document.createComment('A'));</script>"sv,
        Web::HTML::ParserScriptingMode::Normal, "UTF-8"sv);
    parser->run_until_completion();

    // The style hook can reenter before the script latch is set. Its own latch must still apply
    // only the first cached snapshot to this Document.
    client->m_style_snapshot_generation = 2;
    document->start_customization_scripts();

    EXPECT(client->m_snapshot_requests == 1);
    EXPECT(client->m_style_apply_requests == 1);
    EXPECT(client->m_last_applied_style_generation == 1);
    EXPECT(client->m_last_document.ptr() == document.ptr());
    EXPECT(count_comment(*document, "S"sv) == 1);
    EXPECT(count_comment(*document, "A"sv) == 1);
    EXPECT(wait_until(event_loop, [&] { return count_comment(*document, "I"sv) == 1; }));
    EXPECT(count_comment(*document, "E"sv) == 1);
    EXPECT(count_comment(*document, "C"sv) == 1);
    EXPECT(count_comment(*document, "I"sv) == 1);
    // The load delayer is deliberately still alive: Idle is not waiting for load completion.
    (void)load_delayer;
}

TEST_CASE(document_write_parser_replacement_does_not_requery_or_repeat_start)
{
    Core::EventLoop event_loop;
    ensure_font_plugin_installed();
    auto bootstrap_realm = Web::Bindings::create_a_principal_javascript_realm();
    auto& vm = Web::Bindings::main_thread_vm();
    auto client = vm.heap().allocate<TestPageClient>();
    auto document = create_document(client);
    auto& bootstrap_settings = Web::Bindings::principal_host_defined_environment_settings_object(*bootstrap_realm);
    EXPECT(vm.pop_execution_context() == &bootstrap_settings.realm_execution_context());
    EXPECT(vm.execution_context_stack().is_empty());

    client->m_descriptors.append(descriptor("start"sv, "document.appendChild(document.createComment('S'));"sv, Web::Customization::WireDocumentScriptRunStage::Start));
    auto parser = Web::HTML::HTMLParser::create_from_byte_string(*document,
        "<script>setTimeout(() => { document.open(); document.write(\"<script>let sawStartAgain = false; for (let i = 0; i < document.childNodes.length; ++i) if (document.childNodes[i].nodeType === 8 && document.childNodes[i].data === 'S') sawStartAgain = true; if (sawStartAgain) throw new Error('old start node survived document.open'); window.documentWriteReplacementRan = true;<\\/script>\"); document.close(); }, 0);</script>"sv,
        Web::HTML::ParserScriptingMode::Normal, "UTF-8"sv);
    parser->run_until_completion();

    EXPECT(count_comment(*document, "S"sv) == 1);
    EXPECT(client->m_style_apply_requests == 1);
    auto check_replacement = [&] {
        auto check = Web::HTML::ClassicScript::create(ByteString { "document-write-check.js"sv }, "window.documentWriteReplacementRan === true;"_utf16,
            document->relevant_settings_object(), document->base_url());
        auto result = check->run_and_rethrow_errors();
        return result.type() != JS::Completion::Type::Throw && result.value().is_boolean() && result.value().as_bool();
    };
    EXPECT(wait_until(event_loop, check_replacement));
    EXPECT(client->m_snapshot_requests == 1);
    EXPECT(client->m_style_apply_requests == 1);
    EXPECT(count_comment(*document, "S"sv) == 0);
    auto check = Web::HTML::ClassicScript::create(ByteString { "document-write-check.js"sv }, "window.documentWriteReplacementRan === true;"_utf16,
        document->relevant_settings_object(), document->base_url());
    auto result = check->run_and_rethrow_errors();
    EXPECT(result.type() != JS::Completion::Type::Throw);
    EXPECT(result.value().is_boolean() && result.value().as_bool());
    (void)event_loop;
}
