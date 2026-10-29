/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibCore/EventLoop.h>
#include <LibGC/CellAllocator.h>
#include <LibJS/Runtime/NativeFunction.h>
#include <LibJS/Runtime/Realm.h>
#include <LibJS/Script.h>
#include <LibTest/TestCase.h>
#include <LibWeb/Bindings/MainThreadVM.h>
#include <LibWeb/Customization/ScriptWorld.h>
#include <LibWeb/DOM/Document.h>
#include <LibWeb/HTML/BrowsingContext.h>
#include <LibWeb/HTML/LocalTraversableNavigable.h>
#include <LibWeb/HTML/Parser/HTMLParser.h>
#include <LibWeb/HTML/Scripting/ClassicScript.h>
#include <LibWeb/HTML/Window.h>
#include <LibWeb/Page/Page.h>
#include <LibWeb/Platform/FontPlugin.h>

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
        visitor.visit(m_last_document);
        visitor.visit(m_world);
        visitor.visit(m_second_world);
    }

    virtual void page_will_parse_document(Web::DOM::Document& document) override
    {
        ++m_hook_calls;
        if (m_last_document.ptr() == &document)
            return;
        m_last_document = document;
        ++m_injection_count;

        auto created_world = Web::Customization::ScriptWorld::create(document);
        VERIFY(!created_world.is_exception());
        m_world = created_world.release_value();
        auto result = m_world->run("globalThis.privateMarker = 'isolated'; document.extensionMarker = 1; document.appendChild(document.createComment('customized-before-author'));"_utf16);
        VERIFY(!result.is_error());
        VERIFY(result.value().type() != JS::Completion::Type::Throw);
    }

    GC::Ptr<Web::Page> m_page;
    GC::Ptr<Web::DOM::Document> m_last_document;
    GC::Ptr<Web::Customization::ScriptWorld> m_world;
    GC::Ptr<Web::Customization::ScriptWorld> m_second_world;
    size_t m_hook_calls { 0 };
    size_t m_injection_count { 0 };
    u64 m_next_cross_process_id { 1 };
};

GC_DEFINE_ALLOCATOR(TestPageClient);

}

TEST_CASE(document_start_world_is_private_and_runs_before_inline_author_script)
{
    Core::EventLoop event_loop;
    Web::Platform::FontPlugin font_plugin(false);
    Web::Platform::FontPlugin::install(font_plugin);
    auto principal_realm = Web::Bindings::create_a_principal_javascript_realm();
    auto& vm = Web::Bindings::main_thread_vm();
    auto client = vm.heap().allocate<TestPageClient>();
    auto page = Web::Page::create(client);
    client->m_page = page.ptr();
    auto traversable = Web::HTML::LocalTraversableNavigable::create_a_new_top_level_traversable(page, nullptr, {});
    page->set_top_level_traversable(traversable);
    auto document = GC::Ref { *traversable->active_document() };
    (void)principal_realm;

    // The newly created traversable already has an initial about:blank tree. This test
    // feeds a fresh document stream to the same Document, so clear that tree first.
    document->remove_all_children();

    auto inactive_document = Web::DOM::Document::create_for_fragment_parsing(*page, *document->window());
    EXPECT(Web::Customization::ScriptWorld::create(*inactive_document).is_exception());

    auto parser = Web::HTML::HTMLParser::create_from_byte_string(*document,
        "<!doctype html><script>window.authorRan = true; window.authorSawPrivateMarker = typeof privateMarker !== 'undefined'; window.authorSawDocumentExpando = typeof document.extensionMarker !== 'undefined'; window.authorSawComment = false; for (let i = 0; i < document.childNodes.length; ++i) { const node = document.childNodes[i]; if (node.nodeType === 8 && node.data === 'customized-before-author') window.authorSawComment = true; } if (window.authorSawPrivateMarker || window.authorSawDocumentExpando || !window.authorSawComment) throw new Error('document-start invariant failed');</script>"sv,
        Web::HTML::ParserScriptingMode::Normal, "UTF-8"sv);
    parser->run_until_completion();

    EXPECT_EQ(client->m_injection_count, 1u);
    VERIFY(client->m_world);
    auto second_world = Web::Customization::ScriptWorld::create(*document);
    VERIFY(!second_world.is_exception());
    client->m_second_world = second_world.release_value();
    auto isolation_result = client->m_second_world->run("(() => { let found = false; for (let i = 0; i < document.childNodes.length; ++i) { const node = document.childNodes[i]; if (node.nodeType === 8 && node.data === 'customized-before-author') found = true; } return typeof privateMarker === 'undefined' && typeof document.extensionMarker === 'undefined' && found; })();"_utf16);
    VERIFY(!isolation_result.is_error());
    VERIFY(isolation_result.value().type() != JS::Completion::Type::Throw);
    EXPECT(isolation_result.value().value().as_bool());

    auto principal_observations = Web::HTML::ClassicScript::create(ByteString { "principal-world-observations.js"sv },
        "window.authorRan === true && window.authorSawPrivateMarker === false && window.authorSawDocumentExpando === false && window.authorSawComment === true;"_utf16,
        document->relevant_settings_object(), document->base_url());
    auto observations_result = principal_observations->run();
    EXPECT(observations_result.type() != JS::Completion::Type::Throw);
    EXPECT(observations_result.value().as_bool());

    auto syntax_error = client->m_world->run("let = ;"_utf16);
    VERIFY(!syntax_error.is_error());
    EXPECT(syntax_error.value().type() == JS::Completion::Type::Throw);
    auto runtime_error = client->m_world->run("throw new Error('preserved');"_utf16);
    VERIFY(!runtime_error.is_error());
    EXPECT(runtime_error.value().type() == JS::Completion::Type::Throw);

    // Reuse the same Document with a replacement parser after removing the prior parsed tree.
    document->remove_all_children();
    auto another_parser = Web::HTML::HTMLParser::create_from_byte_string(*document, "<p>replacement parser</p>"sv, Web::HTML::ParserScriptingMode::Normal, "UTF-8"sv);
    another_parser->run_until_completion();
    EXPECT_EQ(client->m_injection_count, 1u);
    EXPECT(client->m_hook_calls >= 2);

    auto div = document->create_element("div"_utf16_fly_string, Web::Bindings::ElementCreationOptions {}).release_value();
    auto hook_calls_before_fragment = client->m_hook_calls;
    auto fragment = Web::HTML::HTMLParser::parse_html_fragment(div, "<b>fragment</b>"_utf16);
    VERIFY(!fragment.is_exception());
    EXPECT_EQ(client->m_hook_calls, hook_calls_before_fragment);

    client->m_world->detach();
    EXPECT(client->m_world->run("1;"_utf16).is_error());
    client->m_second_world->detach();
}
