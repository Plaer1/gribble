/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/JsonObject.h>
#include <AK/JsonParser.h>
#include <LibCore/AnonymousBuffer.h>
#include <LibCore/EventLoop.h>
#include <LibGC/CellAllocator.h>
#include <LibGfx/Palette.h>
#include <LibGfx/SystemTheme.h>
#include <LibTest/TestCase.h>
#include <LibWeb/Bindings/MainThreadVM.h>
#include <LibWeb/Customization/ScriptWorld.h>
#include <LibWeb/DOM/Document.h>
#include <LibWeb/DOM/ElementFactory.h>
#include <LibWeb/HTML/BrowsingContext.h>
#include <LibWeb/HTML/EventLoop/EventLoop.h>
#include <LibWeb/HTML/LocalTraversableNavigable.h>
#include <LibWeb/HTML/Parser/HTMLParser.h>
#include <LibWeb/HTML/Scripting/ClassicScript.h>
#include <LibWeb/HTML/Scripting/Environments.h>
#include <LibWeb/HTML/Window.h>
#include <LibWeb/Namespace.h>
#include <LibWeb/Page/Page.h>
#include <LibWeb/Platform/FontPlugin.h>

namespace {

struct CapturedGMRequest {
    String token;
    u64 request_id { 0 };
    String operation;
    String payload;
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
        visitor.visit(m_last_document);
        visitor.visit(m_world);
        visitor.visit(m_second_world);
        visitor.visit(m_value_sibling_world);
        visitor.visit(m_value_reinstalled_world);
        visitor.visit(m_value_grant_matrix_world);
        visitor.visit(m_open_tab_options_world);
    }

    virtual void customization_send_gm_request(String const& token, u64 request_id, String const& operation, String const& payload) override
    {
        m_gm_requests.append({ token, request_id, operation, payload });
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
        VERIFY(result.value());
    }

    GC::Ptr<Web::Page> m_page;
    GC::Ptr<Web::DOM::Document> m_last_document;
    GC::Ptr<Web::Customization::ScriptWorld> m_world;
    GC::Ptr<Web::Customization::ScriptWorld> m_second_world;
    GC::Ptr<Web::Customization::ScriptWorld> m_value_sibling_world;
    GC::Ptr<Web::Customization::ScriptWorld> m_value_reinstalled_world;
    GC::Ptr<Web::Customization::ScriptWorld> m_value_grant_matrix_world;
    GC::Ptr<Web::Customization::ScriptWorld> m_open_tab_options_world;
    Gfx::Palette m_palette;
    Vector<CapturedGMRequest> m_gm_requests;
    size_t m_hook_calls { 0 };
    size_t m_injection_count { 0 };
    u64 m_next_cross_process_id { 1 };
};

GC_DEFINE_ALLOCATOR(TestPageClient);

static String value_response(u64 request_id, bool succeeded)
{
    JsonObject message;
    message.set("type"sv, "response"sv);
    message.set("requestId"sv, request_id);
    message.set("ok"sv, succeeded);
    if (!succeeded)
        message.set("error"sv, "Injected storage failure"sv);
    return message.serialized();
}

static String xhr_load_event(u64 request_id, StringView body, StringView content_type)
{
    JsonObject message;
    message.set("type"sv, "xhr"sv);
    message.set("requestId"sv, request_id);
    message.set("event"sv, "load"sv);
    message.set("readyState"sv, 4);
    message.set("status"sv, 200);
    message.set("statusText"sv, "OK"sv);
    message.set("finalUrl"sv, "https://fixture.invalid/response"sv);
    message.set("contentType"sv, content_type);
    message.set("body"sv, body);
    return message.serialized();
}

static String xhr_terminal_event(u64 request_id, StringView event)
{
    JsonObject message;
    message.set("type"sv, "xhr"sv);
    message.set("requestId"sv, request_id);
    message.set("event"sv, event);
    message.set("readyState"sv, 4);
    message.set("status"sv, 0);
    message.set("finalUrl"sv, "https://fixture.invalid/response"sv);
    message.set("error"sv, "fixture terminal without body"sv);
    return message.serialized();
}

static String xhr_headers_received_event(u64 request_id, u32 status, StringView final_url, StringView response_headers)
{
    JsonObject message;
    message.set("type"sv, "xhr"sv);
    message.set("requestId"sv, request_id);
    message.set("event"sv, "headers"sv);
    message.set("readyState"sv, 2);
    message.set("status"sv, status);
    message.set("statusText"sv, "OK"sv);
    message.set("finalUrl"sv, final_url);
    message.set("responseHeaders"sv, response_headers);
    message.set("loaded"sv, 0);
    message.set("total"sv, 4);
    return message.serialized();
}

static String xhr_loadstart_event(u64 request_id)
{
    JsonObject message;
    message.set("type"sv, "xhr"sv);
    message.set("requestId"sv, request_id);
    message.set("event"sv, "loadstart"sv);
    message.set("readyState"sv, 1);
    return message.serialized();
}

static bool world_assertion_succeeds(Web::Customization::ScriptWorld& world, StringView condition)
{
    auto source = MUST(String::formatted("if (!({})) throw new Error('customization test assertion failed');", condition));
    auto completion = world.run(Utf16String::from_utf8(source.bytes_as_string_view()));
    return !completion.is_error() && completion.value();
}

static bool principal_assertion_succeeds(Web::DOM::Document& document, StringView condition)
{
    auto source = MUST(String::formatted("if (!({})) throw new Error('customization test assertion failed');", condition));
    auto script = Web::HTML::ClassicScript::create(ByteString { "customization-assertion.js"sv },
        Utf16String::from_utf8(source.bytes_as_string_view()), document.relevant_settings_object(), document.base_url());
    return script->run();
}

static String value_broadcast(StringView origin_id, u64 request_id, StringView stored_value, u32 revision = 1, StringView incarnation = "incarnation-a"sv, StringView key = "key"sv)
{
    JsonObject message;
    message.set("type"sv, "value-changed"sv);
    message.set("key"sv, key);
    message.set("value"sv, stored_value);
    message.set("revision"sv, revision);
    message.set("installationIncarnation"sv, incarnation);
    message.set("originId"sv, origin_id);
    message.set("originRequestId"sv, request_id);
    return message.serialized();
}

static String value_broadcast_batch(StringView origin_id, u64 request_id, StringView first_key, StringView first_value, StringView second_key, StringView second_value)
{
    JsonArray changes;
    JsonObject first;
    first.set("key"sv, first_key);
    first.set("value"sv, first_value);
    changes.must_append(JsonValue { move(first) });
    JsonObject second;
    second.set("key"sv, second_key);
    second.set("value"sv, second_value);
    changes.must_append(JsonValue { move(second) });

    JsonObject message;
    message.set("type"sv, "value-changed-batch"sv);
    message.set("changes"sv, move(changes));
    message.set("revision"sv, 1);
    message.set("installationIncarnation"sv, "incarnation-a"sv);
    message.set("originId"sv, origin_id);
    message.set("originRequestId"sv, request_id);
    return message.serialized();
}

}

TEST_CASE(document_start_world_is_private_and_runs_before_inline_author_script)
{
    Core::EventLoop event_loop;
    Web::Platform::FontPlugin::install(false);
    auto& bootstrap = Web::Bindings::create_a_window_for_testing();
    auto client = GC::Heap::the().allocate<TestPageClient>();
    auto page = Web::Page::create(client);
    client->m_page = page.ptr();
    auto traversable = Web::HTML::LocalTraversableNavigable::create_a_new_top_level_traversable(page, nullptr, {});
    page->set_top_level_traversable(traversable);
    auto document = GC::Ref { *traversable->active_document() };
    Web::HTML::clean_up_after_running_script(bootstrap.relevant_settings_object());
    EXPECT(Web::HTML::javascript_execution_context_stack_is_empty());

    // The newly created traversable already has an initial about:blank tree. This test
    // feeds a fresh document stream to the same Document, so clear that tree first.
    document->remove_all_children();

    auto inactive_document = Web::DOM::Document::create_for_fragment_parsing(*page, *document->window());
    EXPECT(Web::Customization::ScriptWorld::create(*inactive_document).is_exception());

    auto parser = Web::HTML::HTMLParser::create_from_byte_string(*document,
        "<!doctype html><script>window.authorRan = true; window.authorSawPrivateMarker = typeof privateMarker !== 'undefined'; window.authorSawDocumentExpando = typeof document.extensionMarker !== 'undefined'; window.authorSawComment = false; for (let i = 0; i < document.childNodes.length; ++i) { const node = document.childNodes[i]; if (node.nodeType === 8 && node.data === 'customized-before-author') window.authorSawComment = true; } if (window.authorSawPrivateMarker || window.authorSawDocumentExpando || !window.authorSawComment) throw new Error('document-start invariant failed');</script>"sv,
        Web::HTML::ParserScriptingMode::Normal, "UTF-8"sv);
    parser->run();

    EXPECT_EQ(client->m_injection_count, 1u);
    VERIFY(client->m_world);
    auto second_world = Web::Customization::ScriptWorld::create(*document);
    VERIFY(!second_world.is_exception());
    client->m_second_world = second_world.release_value();
    auto isolation_check = client->m_second_world->run(R"~~~(
        let foundCustomizedComment = false;
        for (let i = 0; i < document.childNodes.length; ++i) {
            const node = document.childNodes[i];
            if (node.nodeType === 8 && node.data === 'customized-before-author')
                foundCustomizedComment = true;
        }
        if (typeof privateMarker !== 'undefined' || typeof document.extensionMarker !== 'undefined' || !foundCustomizedComment)
            throw new Error('isolated-world visibility check failed');)~~~"_utf16);
    VERIFY(!isolation_check.is_error());
    EXPECT(isolation_check.value());

    auto gm_install = client->m_second_world->install_gm_api("policy-test"sv,
        R"({"data":{"grants":[],"values":{},"resources":{},"info":{"script":{"name":"policy-test"}}}})"sv);
    VERIFY(!gm_install.is_error());
    EXPECT(world_assertion_succeeds(*client->m_second_world, "typeof unsafeWindow === 'undefined' && typeof GM_getResourceText === 'undefined' && typeof GM_getResourceURL === 'undefined'"sv));

    auto grant_matrix_world = Web::Customization::ScriptWorld::create(*document);
    VERIFY(!grant_matrix_world.is_exception());
    client->m_value_grant_matrix_world = grant_matrix_world.release_value();
    auto grant_matrix_install = client->m_value_grant_matrix_world->install_gm_api("grant-matrix"sv,
        R"({"data":{"grants":["GM_getValue","GM.setValue","GM_getResourceURL"],"values":{"key":"\"stored\""},"resources":{},"info":{"script":{"name":"grant-matrix"}}}})"sv);
    VERIFY(!grant_matrix_install.is_error());
    EXPECT(world_assertion_succeeds(*client->m_value_grant_matrix_world, R"~~~(
        typeof GM_getValue === 'function' && typeof GM.getValue === 'undefined' &&
        typeof GM_listValues === 'undefined' && typeof GM.listValues === 'undefined' &&
        typeof GM_getValues === 'undefined' && typeof GM.getValues === 'undefined' &&
        typeof GM_addValueChangeListener === 'undefined' && typeof GM.addValueChangeListener === 'undefined' &&
        typeof GM_setValue === 'undefined' && typeof GM.setValue === 'function' &&
        typeof GM_setValues === 'undefined' && typeof GM.setValues === 'undefined' &&
        typeof GM_deleteValue === 'undefined' && typeof GM.deleteValue === 'undefined' &&
        typeof GM_getResourceURL === 'function' && typeof GM_getResourceText === 'undefined' &&
        typeof GM.getResourceUrl === 'undefined' && typeof GM.getResourceURL === 'undefined' && typeof GM.getResourceText === 'undefined')~~~"sv));

    auto modern_dom_world_result = Web::Customization::ScriptWorld::create(*document);
    VERIFY(!modern_dom_world_result.is_exception());
    auto modern_dom_world = modern_dom_world_result.release_value();
    auto modern_dom_install = modern_dom_world->install_gm_api("modern-dom-helpers"sv,
        R"({"data":{"grants":["GM.addStyle","GM.addElement"],"values":{},"resources":{},"info":{"script":{"name":"modern-dom-helpers"}}}})"sv);
    VERIFY(!modern_dom_install.is_error());
    auto modern_dom_run = modern_dom_world->run(R"~~~(
        globalThis.modernDOMResult = null;
        (async () => {
            const style = GM.addStyle('/* synchronous modern style */');
            const parent = document.createElement('div');
            const element = GM.addElement(parent, 'span', { textContent: 'sync' });
            element.dataset.immediateMutation = 'worked';
            const awaitedStyle = await GM.addStyle('/* awaited modern style */');
            const awaitedElement = await GM.addElement(parent, 'b', { textContent: 'awaited' });
            globalThis.modernDOMResult = [
                typeof GM_addStyle === 'undefined', typeof GM_addElement === 'undefined',
                style instanceof HTMLStyleElement && style.isConnected && typeof style.then === 'undefined',
                element instanceof HTMLSpanElement && parent.firstChild === element && element.dataset.immediateMutation === 'worked',
                awaitedStyle instanceof HTMLStyleElement && awaitedStyle.isConnected,
                awaitedElement instanceof HTMLElement && parent.lastChild === awaitedElement,
            ];
        })();)~~~"_utf16);
    VERIFY(!modern_dom_run.is_error());
    Web::HTML::perform_a_microtask_checkpoint();
    EXPECT(world_assertion_succeeds(*modern_dom_world, "JSON.stringify(modernDOMResult) === JSON.stringify([true, true, true, true, true, true])"sv));

    auto legacy_dom_world_result = Web::Customization::ScriptWorld::create(*document);
    VERIFY(!legacy_dom_world_result.is_exception());
    auto legacy_dom_world = legacy_dom_world_result.release_value();
    auto legacy_dom_install = legacy_dom_world->install_gm_api("legacy-dom-helpers"sv,
        R"({"data":{"grants":["GM_addStyle","GM_addElement"],"values":{},"resources":{},"info":{"script":{"name":"legacy-dom-helpers"}}}})"sv);
    VERIFY(!legacy_dom_install.is_error());
    auto legacy_dom_run = legacy_dom_world->run(R"~~~(
        const style = GM_addStyle('/* synchronous legacy style */');
        const parent = document.createElement('div');
        const element = GM_addElement(parent, 'span', { textContent: 'legacy' });
        globalThis.legacyDOMResult = [
            typeof GM.addStyle === 'undefined', typeof GM.addElement === 'undefined',
            style instanceof HTMLStyleElement && style.isConnected && typeof style.then === 'undefined',
            element instanceof HTMLSpanElement && parent.firstChild === element,
        ];)~~~"_utf16);
    VERIFY(!legacy_dom_run.is_error());
    EXPECT(world_assertion_succeeds(*legacy_dom_world, "JSON.stringify(legacyDOMResult) === JSON.stringify([true, true, true, true])"sv));

    auto open_tab_options_world = Web::Customization::ScriptWorld::create(*document);
    VERIFY(!open_tab_options_world.is_exception());
    client->m_open_tab_options_world = open_tab_options_world.release_value();
    auto open_tab_install = client->m_open_tab_options_world->install_gm_api("open-tab-options"sv,
        R"({"token":"open-tab-options-token","data":{"grants":["GM_openInTab","GM.openInTab"],"values":{},"resources":{},"info":{"script":{"name":"open-tab-options"}}}})"sv);
    VERIFY(!open_tab_install.is_error());
    client->m_gm_requests.clear();
    auto open_tab_options = client->m_open_tab_options_world->run(R"~~~(
        GM_openInTab('https://fixture.invalid/legacy-background', true);
        GM_openInTab('https://fixture.invalid/legacy-foreground', false);
        GM.openInTab('https://fixture.invalid/modern-boolean-background', true);
        GM.openInTab('https://fixture.invalid/modern-boolean-foreground', false);
        GM.openInTab('https://fixture.invalid/active-background', { active: false });
        GM.openInTab('https://fixture.invalid/active-foreground', { active: true });
        GM.openInTab('https://fixture.invalid/load-background', { loadInBackground: true });
        GM.openInTab('https://fixture.invalid/load-foreground', { loadInBackground: false });
        GM.openInTab('https://fixture.invalid/active-precedence', { active: true, loadInBackground: true });
        GM.openInTab('https://fixture.invalid/background-precedence', { active: false, loadInBackground: false });
        GM.openInTab('https://fixture.invalid/omitted-options', {});
    )~~~"_utf16);
    VERIFY(!open_tab_options.is_error());
    VERIFY(open_tab_options.value());
    static constexpr Array<StringView, 11> expected_open_tab_payloads {
        R"({"url":"https://fixture.invalid/legacy-background","active":false})"sv,
        R"({"url":"https://fixture.invalid/legacy-foreground","active":true})"sv,
        R"({"url":"https://fixture.invalid/modern-boolean-background","active":false})"sv,
        R"({"url":"https://fixture.invalid/modern-boolean-foreground","active":true})"sv,
        R"({"url":"https://fixture.invalid/active-background","active":false})"sv,
        R"({"url":"https://fixture.invalid/active-foreground","active":true})"sv,
        R"({"url":"https://fixture.invalid/load-background","active":false})"sv,
        R"({"url":"https://fixture.invalid/load-foreground","active":true})"sv,
        R"({"url":"https://fixture.invalid/active-precedence","active":true})"sv,
        R"({"url":"https://fixture.invalid/background-precedence","active":false})"sv,
        R"({"url":"https://fixture.invalid/omitted-options","active":true})"sv,
    };
    ASSERT(client->m_gm_requests.size() == expected_open_tab_payloads.size());
    for (size_t index = 0; index < expected_open_tab_payloads.size(); ++index) {
        EXPECT_EQ(client->m_gm_requests[index].operation, "openInTab"sv);
        EXPECT_EQ(client->m_gm_requests[index].payload, expected_open_tab_payloads[index]);
    }
    client->m_gm_requests.clear();

    EXPECT(principal_assertion_succeeds(*document, "window.authorRan === true && window.authorSawPrivateMarker === false && window.authorSawDocumentExpando === false && window.authorSawComment === true"sv));

    auto syntax_error = client->m_world->run("let = ;"_utf16);
    VERIFY(!syntax_error.is_error());
    EXPECT(!syntax_error.value());
    auto runtime_error = client->m_world->run("throw new Error('preserved');"_utf16);
    VERIFY(!runtime_error.is_error());
    EXPECT(!runtime_error.value());

    // Reuse the same Document with a replacement parser after removing the prior parsed tree.
    document->remove_all_children();
    auto another_parser = Web::HTML::HTMLParser::create_from_byte_string(*document, "<p>replacement parser</p>"sv, Web::HTML::ParserScriptingMode::Normal, "UTF-8"sv);
    another_parser->run();
    EXPECT_EQ(client->m_injection_count, 1u);
    EXPECT(client->m_hook_calls >= 2);

    auto div = MUST(Web::DOM::create_element(*document, "div"_utf16_fly_string, Web::Namespace::HTML));
    auto hook_calls_before_fragment = client->m_hook_calls;
    auto fragment = Web::HTML::HTMLParser::parse_html_fragment(div, "<b>fragment</b>"_utf16);
    VERIFY(!fragment.is_exception());
    EXPECT_EQ(client->m_hook_calls, hook_calls_before_fragment);

    // Legacy value APIs must remain synchronously readable while a write is in flight, but
    // reconcile back to the last browser-committed value if persistence fails.
    Vector<Web::Customization::WireDocumentScriptStoredValue> committed_values { { "key"_string, "\"committed\""_string } };
    auto value_world_install = client->m_world->install_gm_api("value-test"sv,
        R"({"token":"value-token-a","data":{"revision":1,"installationIncarnation":"incarnation-a","valueChangeOriginId":"origin-a","grants":["GM_getValue","GM_setValue","GM.setValue","GM_setValues","GM.setValues","GM_deleteValue","GM.deleteValue","GM_deleteValues","GM.deleteValues","GM_addValueChangeListener"],"resources":{},"info":{"script":{"name":"value-test"}}}})"sv, committed_values);
    VERIFY(!value_world_install.is_error());
    auto value_sibling_created = Web::Customization::ScriptWorld::create(*document);
    VERIFY(!value_sibling_created.is_exception());
    client->m_value_sibling_world = value_sibling_created.release_value();
    auto sibling_install = client->m_value_sibling_world->install_gm_api("value-test"sv,
        R"({"token":"value-token-b","data":{"revision":1,"installationIncarnation":"incarnation-a","valueChangeOriginId":"origin-b","grants":["GM_getValue","GM_setValue","GM.setValue","GM_setValues","GM.setValues","GM_deleteValue","GM.deleteValue","GM_deleteValues","GM.deleteValues","GM_addValueChangeListener"],"resources":{},"info":{"script":{"name":"value-test"}}}})"sv, committed_values);
    VERIFY(!sibling_install.is_error());

    auto legacy_write = client->m_world->run(R"~~~(globalThis.valueEvents = [];
        GM_addValueChangeListener("key", (...args) => valueEvents.push(args));
        GM_setValue("key", "legacy");
        globalThis.readAfterLegacyWrite = GM_getValue("key");)~~~"_utf16);
    VERIFY(!legacy_write.is_error());
    VERIFY(legacy_write.value());
    EXPECT_EQ(client->m_gm_requests.size(), 1u);
    EXPECT(world_assertion_succeeds(*client->m_world, "readAfterLegacyWrite === 'legacy' && GM_getValue('key') === 'legacy' && valueEvents.length === 1 && valueEvents[0][0] === 'key' && valueEvents[0][1] === 'committed' && valueEvents[0][2] === 'legacy' && valueEvents[0][3] === false"sv));

    auto legacy_failure = value_response(client->m_gm_requests[0].request_id, false);
    Web::Customization::ScriptWorld::dispatch_gm_message(*page, "value-token-a"sv, ""sv, legacy_failure);
    EXPECT(world_assertion_succeeds(*client->m_world, "GM_getValue('key') === 'committed' && valueEvents.length === 2 && valueEvents[1][0] === 'key' && valueEvents[1][1] === 'legacy' && valueEvents[1][2] === 'committed' && valueEvents[1][3] === false"sv));

    // Promise writes reject on the same deterministic failure and share rollback semantics.
    auto promise_write = client->m_world->run("globalThis.promiseWriteRejected = false; GM.setValue('key', 'promise').then(() => {}, () => { promiseWriteRejected = true; });"_utf16);
    VERIFY(!promise_write.is_error());
    EXPECT_EQ(client->m_gm_requests.size(), 2u);
    auto promise_failure = value_response(client->m_gm_requests[1].request_id, false);
    Web::Customization::ScriptWorld::dispatch_gm_message(*page, "value-token-a"sv, ""sv, promise_failure);
    Web::HTML::perform_a_microtask_checkpoint();
    EXPECT(world_assertion_succeeds(*client->m_world, "promiseWriteRejected && GM_getValue('key') === 'committed' && valueEvents.length === 4"sv));

    // Same-key writes are optimistic to the script but serialized over the native boundary.
    auto overlapping_writes = client->m_world->run("GM_setValue('key', 'first'); GM_setValue('key', 'second'); globalThis.overlapVisible = GM_getValue('key');"_utf16);
    VERIFY(!overlapping_writes.is_error());
    EXPECT_EQ(client->m_gm_requests.size(), 3u);
    EXPECT_EQ(client->m_gm_requests[2].operation, "setValue"sv);
    auto first_failure = value_response(client->m_gm_requests[2].request_id, false);
    Web::Customization::ScriptWorld::dispatch_gm_message(*page, "value-token-a"sv, ""sv, first_failure);
    EXPECT_EQ(client->m_gm_requests.size(), 4u);
    EXPECT(world_assertion_succeeds(*client->m_world, "overlapVisible === 'second' && GM_getValue('key') === 'second'"sv));

    auto second_success = value_response(client->m_gm_requests[3].request_id, true);
    Web::Customization::ScriptWorld::dispatch_gm_message(*page, "value-token-a"sv, ""sv, second_success);
    auto sibling_received_remote = client->m_value_sibling_world->run("globalThis.siblingEvents = []; GM_addValueChangeListener('key', (...args) => siblingEvents.push(args));"_utf16);
    VERIFY(!sibling_received_remote.is_error());
    auto source_echo = value_broadcast("origin-a"sv, client->m_gm_requests[3].request_id, "\"second\""sv);
    Web::Customization::ScriptWorld::dispatch_gm_message(*page, ""sv, "value-test"sv, source_echo);
    EXPECT(world_assertion_succeeds(*client->m_world, "GM_getValue('key') === 'second' && valueEvents.length === 6"sv));
    EXPECT(world_assertion_succeeds(*client->m_value_sibling_world, "GM_getValue('key') === 'second' && siblingEvents.length === 1 && siblingEvents[0][0] === 'key' && siblingEvents[0][1] === 'committed' && siblingEvents[0][2] === 'second' && siblingEvents[0][3] === true"sv));

    // A remote commit while a local operation is pending updates the committed baseline but
    // leaves the local optimistic overlay visible. A later local failure rebases to that commit.
    auto local_pending = client->m_world->run("GM_setValue('key', 'local-pending');"_utf16);
    VERIFY(!local_pending.is_error());
    EXPECT_EQ(client->m_gm_requests.size(), 5u);
    auto sibling_pending = client->m_value_sibling_world->run("GM_setValue('key', 'remote-commit');"_utf16);
    VERIFY(!sibling_pending.is_error());
    EXPECT_EQ(client->m_gm_requests.size(), 6u);
    auto remote_request = client->m_gm_requests[5];
    auto remote_success = value_response(remote_request.request_id, true);
    Web::Customization::ScriptWorld::dispatch_gm_message(*page, "value-token-b"sv, ""sv, remote_success);
    auto remote_update = value_broadcast("origin-b"sv, remote_request.request_id, "\"remote-commit\""sv);
    Web::Customization::ScriptWorld::dispatch_gm_message(*page, ""sv, "value-test"sv, remote_update);
    EXPECT(world_assertion_succeeds(*client->m_world, "GM_getValue('key') === 'local-pending' && valueEvents[valueEvents.length - 1][0] === 'key' && valueEvents[valueEvents.length - 1][1] === 'second' && valueEvents[valueEvents.length - 1][2] === 'remote-commit' && valueEvents[valueEvents.length - 1][3] === true"sv));
    auto local_pending_failure = value_response(client->m_gm_requests[4].request_id, false);
    Web::Customization::ScriptWorld::dispatch_gm_message(*page, "value-token-a"sv, ""sv, local_pending_failure);
    EXPECT(world_assertion_succeeds(*client->m_world, "GM_getValue('key') === 'remote-commit' && valueEvents[valueEvents.length - 1][0] === 'key' && valueEvents[valueEvents.length - 1][1] === 'local-pending' && valueEvents[valueEvents.length - 1][2] === 'remote-commit' && valueEvents[valueEvents.length - 1][3] === false"sv));

    // A modern bulk call is one optimistic unit and one IPC request. The failed
    // broker response rolls back every key together before the Promise rejects.
    auto bulk_failure_setup = client->m_world->run(R"~~~(
        globalThis.bulkEvents = [];
        GM_addValueChangeListener('bulk-a', (...args) => bulkEvents.push(['a', ...args]));
        GM_addValueChangeListener('bulk-b', (...args) => bulkEvents.push(['b', ...args]));
        globalThis.bulkRejected = false;
        GM.setValues({ 'bulk-a': { value: 1 }, 'bulk-b': [2, 3] }).then(() => {}, () => { bulkRejected = true; });
        globalThis.bulkVisibleTogether = GM_getValue('bulk-a').value === 1 && GM_getValue('bulk-b')[1] === 3;
    )~~~"_utf16);
    VERIFY(!bulk_failure_setup.is_error());
    VERIFY(bulk_failure_setup.value());
    EXPECT_EQ(client->m_gm_requests.size(), 7u);
    EXPECT_EQ(client->m_gm_requests[6].operation, "setValues"sv);
    EXPECT(world_assertion_succeeds(*client->m_world, "bulkVisibleTogether && bulkEvents.length === 2"sv));
    auto bulk_failure = value_response(client->m_gm_requests[6].request_id, false);
    Web::Customization::ScriptWorld::dispatch_gm_message(*page, "value-token-a"sv, ""sv, bulk_failure);
    Web::HTML::perform_a_microtask_checkpoint();
    EXPECT(world_assertion_succeeds(*client->m_world, "bulkRejected && GM_getValue('bulk-a') === undefined && GM_getValue('bulk-b') === undefined && bulkEvents.length === 4"sv));

    // A reentrant listener writes another key while a successful batch is notifying.
    // The complete batch remains visible, while the unrelated key progresses independently.
    auto bulk_reentrant = client->m_world->run(R"~~~(
        globalThis.reentrantSawWholeBatch = false;
        globalThis.reentrantQueued = false;
        let queued = false;
        GM_addValueChangeListener('bulk-a', () => {
            if (queued) return;
            queued = true;
            reentrantSawWholeBatch = GM_getValue('bulk-b') === 4;
            GM_setValue('reentrant-after-bulk', 5);
            reentrantQueued = true;
        });
        globalThis.bulkResolved = false;
        GM.setValues({ 'bulk-a': 3, 'bulk-b': 4 }).then(() => { bulkResolved = true; });
    )~~~"_utf16);
    VERIFY(!bulk_reentrant.is_error());
    VERIFY(bulk_reentrant.value());
    EXPECT_EQ(client->m_gm_requests.size(), 9u);
    EXPECT_EQ(client->m_gm_requests[7].operation, "setValues"sv);
    EXPECT_EQ(client->m_gm_requests[8].operation, "setValue"sv);
    EXPECT(world_assertion_succeeds(*client->m_world, "reentrantSawWholeBatch && reentrantQueued && GM_getValue('bulk-a') === 3 && GM_getValue('bulk-b') === 4"sv));
    Web::Customization::ScriptWorld::dispatch_gm_message(*page, "value-token-a"sv, ""sv, value_response(client->m_gm_requests[7].request_id, true));
    auto batch_sibling_listeners = client->m_value_sibling_world->run(R"~~~(
        globalThis.batchRemoteObservations = [];
        const recordBatchState = () => batchRemoteObservations.push([GM_getValue('bulk-a'), GM_getValue('bulk-b')]);
        GM_addValueChangeListener('bulk-a', recordBatchState);
        GM_addValueChangeListener('bulk-b', recordBatchState);
    )~~~"_utf16);
    VERIFY(!batch_sibling_listeners.is_error());
    auto atomic_sibling_broadcast = value_broadcast_batch("origin-a"sv, client->m_gm_requests[7].request_id, "bulk-a"sv, "3"sv, "bulk-b"sv, "4"sv);
    Web::Customization::ScriptWorld::dispatch_gm_message(*page, ""sv, "value-test"sv, atomic_sibling_broadcast);
    EXPECT(world_assertion_succeeds(*client->m_value_sibling_world, "GM_getValue('bulk-a') === 3 && GM_getValue('bulk-b') === 4 && batchRemoteObservations.length === 2 && batchRemoteObservations.every(values => values[0] === 3 && values[1] === 4)"sv));
    EXPECT(world_assertion_succeeds(*client->m_world, "bulkEvents.length === 6 && GM_getValue('bulk-a') === 3 && GM_getValue('bulk-b') === 4"sv));
    Web::HTML::perform_a_microtask_checkpoint();
    EXPECT_EQ(client->m_gm_requests.size(), 9u);
    EXPECT_EQ(client->m_gm_requests[8].operation, "setValue"sv);
    EXPECT(world_assertion_succeeds(*client->m_world, "bulkResolved && GM_getValue('reentrant-after-bulk') === 5"sv));
    Web::Customization::ScriptWorld::dispatch_gm_message(*page, "value-token-a"sv, ""sv, value_response(client->m_gm_requests[8].request_id, true));

    // A sibling update during the batch changes its committed baseline without
    // overwriting the optimistic view; a failed batch then reveals that baseline.
    auto local_bulk = client->m_world->run("GM.setValues({ 'bulk-a': 6, 'bulk-b': 7 });"_utf16);
    VERIFY(!local_bulk.is_error());
    EXPECT_EQ(client->m_gm_requests.size(), 10u);
    auto sibling_remote = client->m_value_sibling_world->run("GM_setValue('bulk-a', 'sibling-commit');"_utf16);
    VERIFY(!sibling_remote.is_error());
    EXPECT_EQ(client->m_gm_requests.size(), 11u);
    Web::Customization::ScriptWorld::dispatch_gm_message(*page, "value-token-b"sv, ""sv, value_response(client->m_gm_requests[10].request_id, true));
    Web::Customization::ScriptWorld::dispatch_gm_message(*page, ""sv, "value-test"sv, value_broadcast("origin-b"sv, client->m_gm_requests[10].request_id, "\"sibling-commit\""sv, 1, "incarnation-a"sv, "bulk-a"sv));
    EXPECT(world_assertion_succeeds(*client->m_world, "GM_getValue('bulk-a') === 6 && GM_getValue('bulk-b') === 7"sv));
    Web::Customization::ScriptWorld::dispatch_gm_message(*page, "value-token-a"sv, ""sv, value_response(client->m_gm_requests[9].request_id, false));
    EXPECT(world_assertion_succeeds(*client->m_world, "GM_getValue('bulk-a') === 'sibling-commit' && GM_getValue('bulk-b') === 4"sv));

    auto one_item_bulk = client->m_world->run("globalThis.oneItemBulkDone = false; GM.setValues({ 'one-item-bulk': 10 }).then(() => { oneItemBulkDone = true; });"_utf16);
    VERIFY(!one_item_bulk.is_error());
    EXPECT_EQ(client->m_gm_requests.size(), 12u);
    EXPECT_EQ(client->m_gm_requests[11].operation, "setValues"sv);
    Web::Customization::ScriptWorld::dispatch_gm_message(*page, "value-token-a"sv, ""sv, value_response(client->m_gm_requests[11].request_id, true));
    Web::HTML::perform_a_microtask_checkpoint();
    EXPECT(world_assertion_succeeds(*client->m_world, "oneItemBulkDone && GM_getValue('one-item-bulk') === 10"sv));
    auto bulk_delete = client->m_world->run("globalThis.bulkDeleteDone = false; GM.deleteValues(['one-item-bulk']).then(() => { bulkDeleteDone = true; });"_utf16);
    VERIFY(!bulk_delete.is_error());
    EXPECT_EQ(client->m_gm_requests.size(), 13u);
    EXPECT_EQ(client->m_gm_requests[12].operation, "deleteValues"sv);
    Web::Customization::ScriptWorld::dispatch_gm_message(*page, "value-token-a"sv, ""sv, value_response(client->m_gm_requests[12].request_id, true));
    Web::HTML::perform_a_microtask_checkpoint();
    EXPECT(world_assertion_succeeds(*client->m_world, "bulkDeleteDone && GM_getValue('one-item-bulk') === undefined"sv));

    auto legacy_bulk = client->m_world->run("GM_setValues({ 'legacy-bulk-a': true, 'legacy-bulk-b': false }); globalThis.legacyBulkVisible = GM_getValue('legacy-bulk-a') === true && GM_getValue('legacy-bulk-b') === false;"_utf16);
    VERIFY(!legacy_bulk.is_error());
    EXPECT_EQ(client->m_gm_requests.size(), 14u);
    EXPECT_EQ(client->m_gm_requests[13].operation, "setValues"sv);
    EXPECT(world_assertion_succeeds(*client->m_world, "legacyBulkVisible"sv));
    Web::Customization::ScriptWorld::dispatch_gm_message(*page, "value-token-a"sv, ""sv, value_response(client->m_gm_requests[13].request_id, false));
    EXPECT(world_assertion_succeeds(*client->m_world, "GM_getValue('legacy-bulk-a') === undefined && GM_getValue('legacy-bulk-b') === undefined"sv));

    // Overlapping batches wait in per-key order, but unrelated writes dispatch and
    // may finish out of order. Completing the first batch releases the second batch,
    // then a later single-key write on the shared key.
    client->m_gm_requests.clear();
    auto overlapping_batches = client->m_world->run(R"~~~(
        globalThis.firstOverlapDone = false;
        globalThis.secondOverlapDone = false;
        GM.setValues({ 'overlap-a': 1, 'overlap-b': 1 }).then(() => { firstOverlapDone = true; });
        GM.setValues({ 'overlap-b': 2, 'overlap-c': 2 }).then(() => { secondOverlapDone = true; });
        GM_setValue('independent-first', 1);
        GM_setValue('independent-second', 2);
        GM_setValue('overlap-b', 3);
    )~~~"_utf16);
    VERIFY(!overlapping_batches.is_error());
    VERIFY(overlapping_batches.value());
    EXPECT_EQ(client->m_gm_requests.size(), 3u);
    EXPECT_EQ(client->m_gm_requests[0].operation, "setValues"sv);
    EXPECT_EQ(client->m_gm_requests[1].operation, "setValue"sv);
    EXPECT_EQ(client->m_gm_requests[2].operation, "setValue"sv);
    Web::Customization::ScriptWorld::dispatch_gm_message(*page, "value-token-a"sv, ""sv, value_response(client->m_gm_requests[2].request_id, true));
    Web::Customization::ScriptWorld::dispatch_gm_message(*page, "value-token-a"sv, ""sv, value_response(client->m_gm_requests[1].request_id, true));
    EXPECT_EQ(client->m_gm_requests.size(), 3u);
    EXPECT(world_assertion_succeeds(*client->m_world, "!firstOverlapDone && !secondOverlapDone"sv));
    Web::Customization::ScriptWorld::dispatch_gm_message(*page, "value-token-a"sv, ""sv, value_response(client->m_gm_requests[0].request_id, true));
    EXPECT_EQ(client->m_gm_requests.size(), 4u);
    EXPECT_EQ(client->m_gm_requests[3].operation, "setValues"sv);
    Web::Customization::ScriptWorld::dispatch_gm_message(*page, "value-token-a"sv, ""sv, value_response(client->m_gm_requests[3].request_id, true));
    EXPECT_EQ(client->m_gm_requests.size(), 5u);
    EXPECT_EQ(client->m_gm_requests[4].operation, "setValue"sv);
    Web::Customization::ScriptWorld::dispatch_gm_message(*page, "value-token-a"sv, ""sv, value_response(client->m_gm_requests[4].request_id, true));
    Web::HTML::perform_a_microtask_checkpoint();
    EXPECT(world_assertion_succeeds(*client->m_world, "firstOverlapDone && secondOverlapDone && GM_getValue('overlap-a') === 1 && GM_getValue('overlap-b') === 3 && GM_getValue('overlap-c') === 2 && GM_getValue('independent-first') === 1 && GM_getValue('independent-second') === 2"sv));

    client->m_gm_requests.clear();
    auto value_size_limits = client->m_world->run(R"~~~(globalThis.keyLimitRejected = false;
        globalThis.valueLimitRejected = false;
        try { GM_setValue("k".repeat(1025), "no"); } catch (error) { keyLimitRejected = error instanceof RangeError; }
        try { GM_setValue("too-large", "x".repeat(1024 * 1024)); } catch (error) { valueLimitRejected = error instanceof RangeError; }
        globalThis.valueSizeLimitsPassed = keyLimitRejected && valueLimitRejected && GM_getValue("key") === "remote-commit";)~~~"_utf16);
    VERIFY(!value_size_limits.is_error());
    VERIFY(value_size_limits.value());
    EXPECT(world_assertion_succeeds(*client->m_world, "valueSizeLimitsPassed === true"sv));
    EXPECT(client->m_gm_requests.is_empty());

    auto aggregate_limit = client->m_world->run(R"~~~(globalThis.aggregateLimitRejected = false;
        globalThis.aggregateAccepted = 0;
        try {
            for (let i = 0; i < 8; ++i) {
                GM_setValue("aggregate", "x".repeat(600 * 1024));
                ++aggregateAccepted;
            }
        } catch (error) {
            aggregateLimitRejected = error instanceof RangeError;
        }
        globalThis.aggregateLimitPassed = aggregateLimitRejected && aggregateAccepted === 6;)~~~"_utf16);
    VERIFY(!aggregate_limit.is_error());
    VERIFY(aggregate_limit.value());
    EXPECT(world_assertion_succeeds(*client->m_world, "aggregateLimitPassed === true"sv));
    EXPECT_EQ(client->m_gm_requests.size(), 1u);

    auto bulk_waiting_on_overlapping_key = client->m_world->run("GM.setValues({ 'aggregate': 'later', 'queued-with-batch': 7 });"_utf16);
    VERIFY(!bulk_waiting_on_overlapping_key.is_error());
    EXPECT_EQ(client->m_gm_requests.size(), 1u);
    EXPECT(world_assertion_succeeds(*client->m_world, "GM_getValue('aggregate') === 'later' && GM_getValue('queued-with-batch') === 7"sv));

    auto pending_before_revoke = client->m_world->run("GM.setValue('revoke-pending', 'pending').then(() => {}, () => {});"_utf16);
    VERIFY(!pending_before_revoke.is_error());
    EXPECT_EQ(client->m_gm_requests.size(), 2u);
    auto delayed_revoke = R"( { "installationIncarnation" : "incarnation-a", "type" : "revoke" } )"sv;
    Web::Customization::ScriptWorld::dispatch_gm_message(*page, ""sv, "value-test"sv, delayed_revoke);
    Web::HTML::perform_a_microtask_checkpoint();
    EXPECT(client->m_world->run("GM_getValue('key')"_utf16).is_error());
    EXPECT_EQ(client->m_gm_requests.size(), 2u);

    auto old_pending_response = value_response(client->m_gm_requests[0].request_id, true);
    Web::Customization::ScriptWorld::dispatch_gm_message(*page, "value-token-a"sv, ""sv, old_pending_response);
    auto old_incarnation_broadcast = value_broadcast("origin-a"sv, client->m_gm_requests[0].request_id, "\"aggregate\""sv, 1, "incarnation-a"sv);

    // Reinstall the same identifier and revision with a new incarnation. Delayed replies and
    // broadcasts from the old world cannot refill its values or notify its listeners.
    auto reinstalled_world_created = Web::Customization::ScriptWorld::create(*document);
    VERIFY(!reinstalled_world_created.is_exception());
    client->m_value_reinstalled_world = reinstalled_world_created.release_value();
    Vector<Web::Customization::WireDocumentScriptStoredValue> reinstalled_values { { "key"_string, "\"reinstalled\""_string } };
    auto reinstalled = client->m_value_reinstalled_world->install_gm_api("value-test"sv,
        R"({"token":"value-token-reinstalled","data":{"installationId":"value-test","revision":1,"installationIncarnation":"incarnation-b","valueChangeOriginId":"origin-c","grants":["GM_getValue","GM_setValue","GM.setValue","GM.deleteValue","GM_addValueChangeListener","GM_addElement","GM_addStyle","GM_getResourceText","GM_getResourceURL","unsafeWindow"],"resources":{"fixture":{"body":"c2VjcmV0","contentType":"text/plain"},"constructor":{"body":"ZGVjbGFyZWQ=","contentType":"text/plain"}},"info":{"script":{"name":"value-test"}}}})"sv,
        reinstalled_values);
    VERIFY(!reinstalled.is_error());
    auto leaked_resource_accessors = client->m_value_reinstalled_world->run("unsafeWindow.savedResourceText = GM_getResourceText; unsafeWindow.savedResourceURL = GM_getResourceURL;"_utf16);
    VERIFY(!leaked_resource_accessors.is_error());
    VERIFY(leaked_resource_accessors.value());
    EXPECT(principal_assertion_succeeds(*document, "window.savedResourceText('fixture') === 'secret' && window.savedResourceURL('fixture', false) === 'data:text/plain;base64,c2VjcmV0' && window.savedResourceURL('fixture').startsWith('blob:') && window.savedResourceURL('fixture') === window.savedResourceURL('fixture') && window.savedResourceText('toString') === null && window.savedResourceText('constructor') === 'declared' && window.savedResourceURL('toString') === null && window.savedResourceURL('constructor', false) === 'data:text/plain;base64,ZGVjbGFyZWQ='"sv));
    auto late_event_listener = client->m_value_reinstalled_world->run("globalThis.reinstalledEvents = []; GM_addValueChangeListener('key', (...args) => reinstalledEvents.push(args));"_utf16);
    VERIFY(!late_event_listener.is_error());
    // The delayed old-generation revoke must not tear down this same-ID, same-revision reinstall.
    Web::Customization::ScriptWorld::dispatch_gm_message(*page, ""sv, "value-test"sv, delayed_revoke);
    EXPECT(world_assertion_succeeds(*client->m_value_reinstalled_world, "GM_getValue('key') === 'reinstalled' && typeof GM_setValue === 'function'"sv));
    Web::Customization::ScriptWorld::dispatch_gm_message(*page, ""sv, "value-test"sv,
        R"({ "type" : "revoke" })"sv);
    EXPECT(world_assertion_succeeds(*client->m_value_reinstalled_world, "GM_getValue('key') === 'reinstalled' && typeof GM_setValue === 'function'"sv));
    Web::Customization::ScriptWorld::dispatch_gm_message(*page, ""sv, "value-test"sv, old_incarnation_broadcast);
    EXPECT(world_assertion_succeeds(*client->m_value_reinstalled_world, "GM_getValue('key') === 'reinstalled' && reinstalledEvents.length === 0"sv));

    auto page_forged_marker = Web::HTML::ClassicScript::create(ByteString { "forged-marker.js"sv },
        "let forgedMarker = document.createElement('div'); forgedMarker.id = 'page-forged-marker'; forgedMarker.setAttribute('data-ladybird-customization', 'value-test'); document.body.appendChild(forgedMarker);"_utf16,
        document->relevant_settings_object(), document->base_url());
    EXPECT(page_forged_marker->run());
    // Custom element definitions belong to the page. Its reaction re-enters the revoking
    // installation through a synchronous DOM event handled by the userscript.
    auto define_reentrant_element = Web::HTML::ClassicScript::create("reentrant-element.js", R"~~~(
        customElements.define('x-gm-revoke-reentry', class extends HTMLElement {
            disconnectedCallback() { document.dispatchEvent(new Event('gm-revoke-reentry')); }
        });)~~~"_utf16, document->relevant_settings_object(), document->base_url());
    VERIFY(define_reentrant_element->run());
    auto add_owned_nodes = client->m_value_reinstalled_world->run(R"~~~(
        if (customElements !== null) throw new Error('Userscript must not receive the page registry');
        document.addEventListener('gm-revoke-reentry', () => {
            document.documentElement.setAttribute('data-gm-revoke-reentry', 'called');
            try { GM_addElement('div', { id: 'late-gm-node' }); } catch { }
        });
        GM_addElement('x-gm-revoke-reentry', { id: 'gm-owned-element' });
        GM_addStyle('/* gm-owned-style */');)~~~"_utf16);
    VERIFY(!add_owned_nodes.is_error());
    EXPECT(add_owned_nodes.value());
    auto owned_node_quota = client->m_value_reinstalled_world->run(R"~~~(globalThis.ownedNodeQuotaAccepted = (() => {
        const detachedParent = document.createElement('div');
        let added = 0;
        for (let i = 0; i < 1022; ++i) {
            GM_addElement(detachedParent, 'span');
            ++added;
        }
        let rejected = false;
        try { GM_addElement(detachedParent, 'span'); } catch (error) { rejected = error instanceof RangeError; }
        return added === 1022 && rejected;
    })();)~~~"_utf16);
    VERIFY(!owned_node_quota.is_error());
    VERIFY(owned_node_quota.value());
    EXPECT(world_assertion_succeeds(*client->m_value_reinstalled_world, "ownedNodeQuotaAccepted === true"sv));
    Web::Customization::ScriptWorld::dispatch_gm_message(*page, ""sv, "value-test"sv, delayed_revoke);
    EXPECT(principal_assertion_succeeds(*document, "document.getElementById('gm-owned-element') !== null && [...document.querySelectorAll('style')].some(style => style.textContent.includes('gm-owned-style'))"sv));
    Web::Customization::ScriptWorld::dispatch_gm_message(*page, ""sv, "value-test"sv,
        R"( { "installationIncarnation" : "incarnation-b", "type" : "revoke" } )"sv);
    EXPECT(principal_assertion_succeeds(*document, "window.savedResourceText('fixture') === null && window.savedResourceURL('fixture') === null"sv));
    EXPECT(principal_assertion_succeeds(*document, "document.getElementById('gm-owned-element') === null && document.getElementById('late-gm-node') === null && ![...document.querySelectorAll('style')].some(style => style.textContent.includes('gm-owned-style')) && document.getElementById('page-forged-marker')?.getAttribute('data-ladybird-customization') === 'value-test' && document.documentElement.getAttribute('data-gm-revoke-reentry') === 'called'"sv));

    EXPECT(client->m_world->run("GM_setValue('after-revoke', 'no');"_utf16).is_error());
    EXPECT(client->m_gm_requests.size() == 2u);

    // Generic request promises (clipboard, tab handles, and tab closure) register against the
    // request ID returned by the native primitive and settle from the matching response.
    auto clipboard_world_result = Web::Customization::ScriptWorld::create(*document);
    VERIFY(!clipboard_world_result.is_exception());
    auto clipboard_world = clipboard_world_result.release_value();
    auto clipboard_install = clipboard_world->install_gm_api("clipboard-test"sv,
        R"({"token":"clipboard-token","data":{"grants":["GM.setClipboard","GM_setClipboard"],"values":{},"resources":{},"info":{"script":{"name":"clipboard-test"}}}})"sv);
    VERIFY(!clipboard_install.is_error());
    auto clipboard_request = clipboard_world->run("globalThis.clipboardResolved = false; GM.setClipboard('clipboard-data', { mimetype: 'text/html' }).then(() => { clipboardResolved = true; });"_utf16);
    VERIFY(!clipboard_request.is_error());
    VERIFY(clipboard_request.value());
    EXPECT_EQ(client->m_gm_requests.size(), 3u);
    EXPECT_EQ(client->m_gm_requests[2].operation, "setClipboard"sv);
    auto html_clipboard_payload = MUST(JsonParser::parse(client->m_gm_requests[2].payload.bytes_as_string_view())).as_object();
    EXPECT_EQ(html_clipboard_payload.get_string("mimeType"sv).value(), "text/html"sv);
    EXPECT_EQ(html_clipboard_payload.get_string("data"sv).value(), "clipboard-data"sv);
    Web::Customization::ScriptWorld::dispatch_gm_message(*page, "clipboard-token"sv, ""sv,
        value_response(client->m_gm_requests[2].request_id, true));
    Web::HTML::perform_a_microtask_checkpoint();
    EXPECT(world_assertion_succeeds(*clipboard_world, "clipboardResolved === true"sv));

    auto clipboard_failure_request = clipboard_world->run("globalThis.clipboardRejected = false; GM.setClipboard('clipboard-failure', 'text').then(() => {}, () => { clipboardRejected = true; });"_utf16);
    VERIFY(!clipboard_failure_request.is_error());
    EXPECT_EQ(client->m_gm_requests.size(), 4u);
    auto plain_clipboard_payload = MUST(JsonParser::parse(client->m_gm_requests[3].payload.bytes_as_string_view())).as_object();
    EXPECT_EQ(plain_clipboard_payload.get_string("mimeType"sv).value(), "text/plain"sv);
    Web::Customization::ScriptWorld::dispatch_gm_message(*page, "clipboard-token"sv, ""sv,
        value_response(client->m_gm_requests[3].request_id, false));
    Web::HTML::perform_a_microtask_checkpoint();
    EXPECT(world_assertion_succeeds(*clipboard_world, "clipboardRejected === true"sv));

    auto unsupported_clipboard_format = clipboard_world->run(R"~~~(
        globalThis.unsupportedClipboardFormatRejected = false;
        GM.setClipboard('not-written', 'image/svg+xml').catch(error => {
            unsupportedClipboardFormatRejected = error instanceof TypeError;
        });
    )~~~"_utf16);
    VERIFY(!unsupported_clipboard_format.is_error());
    VERIFY(unsupported_clipboard_format.value());
    Web::HTML::perform_a_microtask_checkpoint();
    EXPECT(world_assertion_succeeds(*clipboard_world, "unsupportedClipboardFormatRejected === true"sv));
    EXPECT_EQ(client->m_gm_requests.size(), 4u);

    auto mismatched_clipboard_format = clipboard_world->run(R"~~~(
        globalThis.mismatchedClipboardFormatRejected = false;
        GM.setClipboard('not-written', { type: 'html', mimetype: 'text/plain' }).catch(error => {
            mismatchedClipboardFormatRejected = error instanceof TypeError;
        });
    )~~~"_utf16);
    VERIFY(!mismatched_clipboard_format.is_error());
    VERIFY(mismatched_clipboard_format.value());
    Web::HTML::perform_a_microtask_checkpoint();
    EXPECT(world_assertion_succeeds(*clipboard_world, "mismatchedClipboardFormatRejected === true"sv));
    EXPECT_EQ(client->m_gm_requests.size(), 4u);

    auto legacy_html_clipboard = clipboard_world->run("GM_setClipboard('legacy-html', 'text/html');"_utf16);
    VERIFY(!legacy_html_clipboard.is_error());
    VERIFY(legacy_html_clipboard.value());
    EXPECT_EQ(client->m_gm_requests.size(), 5u);
    auto legacy_html_payload = MUST(JsonParser::parse(client->m_gm_requests[4].payload.bytes_as_string_view())).as_object();
    EXPECT_EQ(legacy_html_payload.get_string("mimeType"sv).value(), "text/html"sv);
    EXPECT_EQ(legacy_html_payload.get_string("data"sv).value(), "legacy-html"sv);

    auto observer_world_result = Web::Customization::ScriptWorld::create(*document);
    VERIFY(!observer_world_result.is_exception());
    auto observer_world = observer_world_result.release_value();
    auto observer_install = observer_world->install_gm_api("observer-test"sv,
        R"({"token":"observer-token","data":{"installationId":"observer-test","installationIncarnation":"observer-incarnation","grants":["unsafeWindow"],"values":{},"resources":{},"info":{"script":{"name":"observer-test"}}}})"sv);
    VERIFY(!observer_install.is_error());
    auto setup_observers = observer_world->run(R"~~~(
        unsafeWindow.__extensionObserverCallbackCount = 0;
        unsafeWindow.__extensionObserverQuotaPassed = false;
        globalThis.extensionObserver = new MutationObserver(() => ++unsafeWindow.__extensionObserverCallbackCount);
        extensionObserver.observe(document.documentElement, { childList: true });
        extensionObserver.disconnect();
        extensionObserver.observe(document.documentElement, { childList: true });
        globalThis.extensionObserverQuotaPassed = (() => {
            globalThis.quotaObservers = [];
            for (let i = 0; i < 1023; ++i) {
                const observer = new MutationObserver(() => {});
                observer.observe(document.documentElement, { childList: true });
                quotaObservers.push(observer);
            }
            let rejected = false;
            try { new MutationObserver(() => {}).observe(document.documentElement, { childList: true }); }
            catch (error) { rejected = error instanceof RangeError; }
            for (const observer of quotaObservers)
                observer.disconnect();
            quotaObservers.length = 0;
            let slotReused = false;
            try {
                globalThis.replacementObserver = new MutationObserver(() => {});
                replacementObserver.observe(document.documentElement, { childList: true });
                slotReused = true;
            } catch { }
            unsafeWindow.__extensionObserverQuotaPassed = rejected;
            unsafeWindow.__extensionObserverSlotReused = slotReused;
            return rejected && slotReused;
        })();)~~~"_utf16);
    VERIFY(!setup_observers.is_error());
    EXPECT(setup_observers.value());

    auto principal_observer = Web::HTML::ClassicScript::create(ByteString { "principal-observer.js"sv },
        "window.__principalObserverCallbackCount = 0; window.__principalObserver = new MutationObserver(() => ++window.__principalObserverCallbackCount); window.__principalObserver.observe(document.documentElement, { childList: true });"_utf16,
        document->relevant_settings_object(), document->base_url());
    EXPECT(principal_observer->run());
    MUST(document->document_element()->append_child(MUST(Web::DOM::create_element(*document, "div"_utf16_fly_string, Web::Namespace::HTML))));
    Web::HTML::perform_a_microtask_checkpoint();
    EXPECT(principal_assertion_succeeds(*document,
        "window.__extensionObserverCallbackCount === 1 && window.__principalObserverCallbackCount === 1 && window.__extensionObserverQuotaPassed === true && window.__extensionObserverSlotReused === true"sv));

    MUST(document->document_element()->append_child(MUST(Web::DOM::create_element(*document, "div"_utf16_fly_string, Web::Namespace::HTML))));
    observer_world->detach();
    Web::HTML::perform_a_microtask_checkpoint();
    // Disconnect must discard the queued extension-world record, while the principal observer still
    // receives this mutation. Split the checks to distinguish a detached callback from lost delivery.
    EXPECT(principal_assertion_succeeds(*document,
        "(window.__extensionObserverCallbackCount === 1 && window.__principalObserverCallbackCount === 2) || (() => { throw new Error('after queued-record checkpoint: extension=' + window.__extensionObserverCallbackCount + ', principal=' + window.__principalObserverCallbackCount); })()"sv));
    MUST(document->document_element()->append_child(MUST(Web::DOM::create_element(*document, "div"_utf16_fly_string, Web::Namespace::HTML))));
    Web::HTML::perform_a_microtask_checkpoint();
    // Future mutations remain visible to the principal observer, but no callback from the detached world runs.
    EXPECT(principal_assertion_succeeds(*document,
        "(window.__extensionObserverCallbackCount === 1 && window.__principalObserverCallbackCount === 3) || (() => { throw new Error('after future-mutation checkpoint: extension=' + window.__extensionObserverCallbackCount + ', principal=' + window.__principalObserverCallbackCount); })()"sv));
    EXPECT(observer_world->run("1;"_utf16).is_error());

    // Inactive documents cannot be entered through WebIDL callbacks. Native revocation must
    // therefore disconnect pending append observers and remove the exact GM-owned connected node
    // without relying on the prelude's callback.
    auto inactive_cleanup_result = Web::Customization::ScriptWorld::create(*document);
    VERIFY(!inactive_cleanup_result.is_exception());
    auto inactive_cleanup_world = inactive_cleanup_result.release_value();
    auto inactive_cleanup_install = inactive_cleanup_world->install_gm_api("inactive-cleanup"sv,
        R"({"token":"inactive-cleanup-token","data":{"installationId":"inactive-cleanup","installationIncarnation":"inactive-cleanup-incarnation","grants":["GM_addElement","GM_addStyle","unsafeWindow"],"values":{},"resources":{},"info":{"script":{"name":"inactive-cleanup"}}}})"sv);
    VERIFY(!inactive_cleanup_install.is_error());

    auto create_adopted_owned_node = inactive_cleanup_world->run(R"~~~(
        unsafeWindow.__gmOwnedForeignDocument = document.implementation.createHTMLDocument('owned-node test');
        const node = GM_addElement('div', { id: 'inactive-owned-node' });
        unsafeWindow.__gmOwnedForeignDocument.body.appendChild(unsafeWindow.__gmOwnedForeignDocument.adoptNode(node));)~~~"_utf16);
    VERIFY(!create_adopted_owned_node.is_error());
    VERIFY(create_adopted_owned_node.value());
    document->remove_all_children();
    auto queued_style = inactive_cleanup_world->run("GM_addStyle('/* inactive-pending-style */');"_utf16);
    VERIFY(!queued_style.is_error());
    VERIFY(queued_style.value());
    auto html_node = MUST(Web::DOM::create_element(*document, "html"_utf16_fly_string, Web::Namespace::HTML));
    MUST(document->append_child(html_node));
    auto connected_owned_node = inactive_cleanup_world->run("GM_addElement('div', { id: 'inactive-owned-node' });"_utf16);
    VERIFY(!connected_owned_node.is_error());
    VERIFY(connected_owned_node.value());

    auto navigable = document->navigable();
    VERIFY(navigable);
    auto replacement_document = Web::DOM::Document::create(*page, *document->window());
    navigable->set_active_document(replacement_document);
    EXPECT(!document->is_fully_active());
    Web::Customization::ScriptWorld::dispatch_gm_message(*page, ""sv, "inactive-cleanup"sv,
        R"({ "installationIncarnation" : "inactive-cleanup-incarnation", "type" : "revoke" })"sv);
    navigable->set_active_document(document);
    EXPECT(document->is_fully_active());
    auto head_node = MUST(Web::DOM::create_element(*document, "head"_utf16_fly_string, Web::Namespace::HTML));
    MUST(html_node->append_child(head_node));
    Web::HTML::perform_a_microtask_checkpoint();
    EXPECT(principal_assertion_succeeds(*document,
        "window.__gmOwnedForeignDocument.getElementById('inactive-owned-node') === null && ![...document.querySelectorAll('style')].some(style => style.textContent.includes('inactive-pending-style'))"sv));
    EXPECT(inactive_cleanup_world->run("GM_addElement('div');"_utf16).is_error());

    auto notification_world_result = Web::Customization::ScriptWorld::create(*document);
    VERIFY(!notification_world_result.is_exception());
    auto notification_world = notification_world_result.release_value();
    auto notification_install = notification_world->install_gm_api("notification-test"sv,
        R"({"token":"notification-test-token","data":{"installationId":"notification-test","installationIncarnation":"notification-test-incarnation","grants":["GM.notification","unsafeWindow"],"values":{},"resources":{},"info":{"script":{"name":"notification-test"}}}})"sv);
    VERIFY(!notification_install.is_error());
    auto start_notification = notification_world->run(R"~~~(
        globalThis.notificationClickCount = 0;
        globalThis.notificationDoneValues = [];
        globalThis.notificationOriginalConsoleError = console.error;
        console.error = () => { throw new Error('fixture console reporter'); };
        const notificationElementsBefore = new Set(document.querySelectorAll('div'));
        globalThis.notificationPromise = GM.notification({
            text: '<img src=x>',
            onclick() { ++notificationClickCount; notificationHost.click(); throw new Error('fixture click callback'); },
            ondone(clicked) { notificationDoneValues.push(clicked); throw new Error('fixture done callback'); },
            timeout: 60000,
        });
        globalThis.notificationHost = [...document.querySelectorAll('div')].find(node => !notificationElementsBefore.has(node));
        if (!notificationHost)
            throw new Error('notification host was not created');
        notificationHost.click();
        globalThis.notificationPromise.then(result => {
            globalThis.notificationResult = result;
            console.error = notificationOriginalConsoleError;
        });)~~~"_utf16);
    VERIFY(!start_notification.is_error());
    VERIFY(start_notification.value());
    Web::HTML::perform_a_microtask_checkpoint();
    EXPECT(world_assertion_succeeds(*notification_world,
        "notificationResult === true && notificationClickCount === 1 && notificationDoneValues.length === 1 && notificationDoneValues[0] === true && notificationHost.isConnected === false"sv));

    auto start_removed_notification = notification_world->run(R"~~~(
        globalThis.removedNotificationDoneCount = 0;
        const notificationElementsBeforeRemove = new Set(document.querySelectorAll('div'));
        globalThis.removableNotificationPromise = GM.notification({
            text: 'remove handle fixture',
            ondone(clicked) { if (clicked === false) ++removedNotificationDoneCount; },
            timeout: 60000,
        });
        globalThis.removableNotificationHost = [...document.querySelectorAll('div')].find(node => !notificationElementsBeforeRemove.has(node));
        globalThis.removeReturnedPromise = removableNotificationPromise.remove() instanceof Promise;
        removableNotificationPromise.remove();
        removableNotificationHost.click();
        globalThis.removeOperationSettled = false;
        removableNotificationPromise.remove().then(() => { removeOperationSettled = true; });
        removableNotificationPromise.then(result => { globalThis.removableNotificationResult = result; });)~~~"_utf16);
    VERIFY(!start_removed_notification.is_error());
    VERIFY(start_removed_notification.value());
    Web::HTML::perform_a_microtask_checkpoint();
    EXPECT(world_assertion_succeeds(*notification_world,
        "removeReturnedPromise === true && removeOperationSettled === true && removableNotificationResult === false && removedNotificationDoneCount === 1 && removableNotificationHost.isConnected === false"sv));

    auto start_revoked_notification = notification_world->run(R"~~~(
        unsafeWindow.__revokedNotificationDoneCount = 0;
        const notificationElementsBeforeRevoke = new Set(document.querySelectorAll('div'));
        globalThis.revokedNotificationPromise = GM.notification({ text: 'pending', ondone() { ++unsafeWindow.__revokedNotificationDoneCount; }, timeout: 60000 });
        globalThis.revokedNotificationPromise.then(result => { unsafeWindow.__revokedNotificationResult = result; });
        unsafeWindow.__revokedNotificationHost = [...document.querySelectorAll('div')].find(node => !notificationElementsBeforeRevoke.has(node));)~~~"_utf16);
    VERIFY(!start_revoked_notification.is_error());
    VERIFY(start_revoked_notification.value());
    Web::Customization::ScriptWorld::dispatch_gm_message(*page, "notification-test-token"sv, "notification-test"sv,
        R"({"type":"revoke","installationIncarnation":"notification-test-incarnation"})"sv);
    Web::HTML::perform_a_microtask_checkpoint();
    EXPECT(principal_assertion_succeeds(*document,
        "window.__revokedNotificationDoneCount === 0 && window.__revokedNotificationHost.isConnected === false && window.__revokedNotificationResult === false"sv));


    auto xhr_world_result = Web::Customization::ScriptWorld::create(*document);
    VERIFY(!xhr_world_result.is_exception());
    auto xhr_world = xhr_world_result.release_value();
    auto xhr_install = xhr_world->install_gm_api("xhr-response-type-test"sv,
        R"({"token":"xhr-response-type-token","data":{"installationId":"xhr-response-type-test","installationIncarnation":"xhr-response-type-incarnation","grants":["GM.xmlHttpRequest","GM_xmlhttpRequest"],"resources":{},"info":{"script":{"name":"xhr-response-type-test"}}}})"sv);
    VERIFY(!xhr_install.is_error());
    client->m_gm_requests.clear();
    auto json_request = xhr_world->run("globalThis.jsonResponse = null; GM.xmlHttpRequest({url: 'https://fixture.invalid/json', responseType: 'json'}).then(value => { jsonResponse = value; });"_utf16);
    VERIFY(!json_request.is_error());
    VERIFY(json_request.value());
    EXPECT_EQ(client->m_gm_requests.size(), 1u);
    Web::Customization::ScriptWorld::dispatch_gm_message(*page, "xhr-response-type-token"sv, ""sv,
        xhr_load_event(client->m_gm_requests[0].request_id, "eyJmaXh0dXJlIjp0cnVlLCJjb3VudCI6N30="sv, "application/json; charset=utf-8"sv));
    Web::HTML::perform_a_microtask_checkpoint();
    EXPECT(world_assertion_succeeds(*xhr_world, "jsonResponse.response.fixture === true && jsonResponse.response.count === 7 && jsonResponse.responseText === null"sv));

    auto charset_json_request = xhr_world->run("globalThis.charsetJsonResponse = null; GM.xmlHttpRequest({url: 'https://fixture.invalid/charset-json', responseType: 'json'}).then(value => { charsetJsonResponse = value; });"_utf16);
    VERIFY(!charset_json_request.is_error());
    EXPECT_EQ(client->m_gm_requests.size(), 2u);
    Web::Customization::ScriptWorld::dispatch_gm_message(*page, "xhr-response-type-token"sv, ""sv,
        xhr_load_event(client->m_gm_requests[1].request_id, "eyJsYWJlbCI6ImNhZsOpIn0="sv, "application/json; charset=windows-1252"sv));
    Web::HTML::perform_a_microtask_checkpoint();
    EXPECT(world_assertion_succeeds(*xhr_world, "charsetJsonResponse.response.label === 'café' && charsetJsonResponse.responseText === null"sv));

    auto charset_text_request = xhr_world->run("globalThis.charsetTextResponse = null; GM.xmlHttpRequest({url: 'https://fixture.invalid/charset-text', responseType: 'text'}).then(value => { charsetTextResponse = value; });"_utf16);
    VERIFY(!charset_text_request.is_error());
    EXPECT_EQ(client->m_gm_requests.size(), 3u);
    Web::Customization::ScriptWorld::dispatch_gm_message(*page, "xhr-response-type-token"sv, ""sv,
        xhr_load_event(client->m_gm_requests[2].request_id, "eyJsYWJlbCI6ImNhZsOpIn0="sv, "application/json; charset=windows-1252"sv));
    Web::HTML::perform_a_microtask_checkpoint();
    EXPECT(world_assertion_succeeds(*xhr_world, "charsetTextResponse.responseText === '{\"label\":\"cafÃ©\"}' && charsetTextResponse.response === '{\"label\":\"cafÃ©\"}'"sv));

    auto malformed_json_request = xhr_world->run("globalThis.malformedJsonResponse = undefined; GM.xmlHttpRequest({url: 'https://fixture.invalid/malformed-json', responseType: 'json'}).then(value => { malformedJsonResponse = value; });"_utf16);
    VERIFY(!malformed_json_request.is_error());
    EXPECT_EQ(client->m_gm_requests.size(), 4u);
    Web::Customization::ScriptWorld::dispatch_gm_message(*page, "xhr-response-type-token"sv, ""sv,
        xhr_load_event(client->m_gm_requests[3].request_id, "eyJmaXh0dXJlIjo="sv, "application/json"sv));
    Web::HTML::perform_a_microtask_checkpoint();
    EXPECT(world_assertion_succeeds(*xhr_world, "malformedJsonResponse.response === null && malformedJsonResponse.responseText === null"sv));

    auto binary_request = xhr_world->run("globalThis.binaryResponse = null; GM.xmlHttpRequest({url: 'https://fixture.invalid/binary', responseType: 'arraybuffer'}).then(value => { binaryResponse = value; });"_utf16);
    VERIFY(!binary_request.is_error());
    EXPECT_EQ(client->m_gm_requests.size(), 5u);
    Web::Customization::ScriptWorld::dispatch_gm_message(*page, "xhr-response-type-token"sv, ""sv,
        xhr_load_event(client->m_gm_requests[4].request_id, "AA9//w=="sv, "application/octet-stream"sv));
    Web::HTML::perform_a_microtask_checkpoint();
    EXPECT(world_assertion_succeeds(*xhr_world, "Array.from(new Uint8Array(binaryResponse.response)).join(',') === '0,15,127,255' && binaryResponse.responseText === null"sv));

    auto blob_request = xhr_world->run("globalThis.blobResponse = null; GM.xmlHttpRequest({url: 'https://fixture.invalid/blob', responseType: 'blob'}).then(value => { blobResponse = value; });"_utf16);
    VERIFY(!blob_request.is_error());
    EXPECT_EQ(client->m_gm_requests.size(), 6u);
    Web::Customization::ScriptWorld::dispatch_gm_message(*page, "xhr-response-type-token"sv, ""sv,
        xhr_load_event(client->m_gm_requests[5].request_id, "AA9//w=="sv, "application/octet-stream"sv));
    Web::HTML::perform_a_microtask_checkpoint();
    EXPECT(world_assertion_succeeds(*xhr_world, "blobResponse.response.size === 4 && blobResponse.response.type === 'application/octet-stream' && blobResponse.responseText === null"sv));

    auto legacy_mutable_options = xhr_world->run(R"~~~(
        globalThis.legacyResponseTypeMutation = null;
        globalThis.legacyResponseOptions = {
            url: 'https://fixture.invalid/mutable-json',
            responseType: 'json',
            onload(response) { legacyResponseTypeMutation = response; },
        };
        GM_xmlhttpRequest(legacyResponseOptions);
        legacyResponseOptions.responseType = 'text';)~~~"_utf16);
    VERIFY(!legacy_mutable_options.is_error());
    EXPECT_EQ(client->m_gm_requests.size(), 7u);
    Web::Customization::ScriptWorld::dispatch_gm_message(*page, "xhr-response-type-token"sv, ""sv,
        xhr_load_event(client->m_gm_requests[6].request_id, "eyJmaXh0dXJlIjp0cnVlLCJjb3VudCI6N30="sv, "application/json; charset=utf-8"sv));
    EXPECT(world_assertion_succeeds(*xhr_world, "legacyResponseTypeMutation.response.fixture === true && legacyResponseTypeMutation.response.count === 7 && legacyResponseTypeMutation.responseText === null"sv));

    auto no_body_json = xhr_world->run("globalThis.noBodyJsonResponse = undefined; GM.xmlHttpRequest({url: 'https://fixture.invalid/no-body-json', responseType: 'json'}).catch(value => { noBodyJsonResponse = value; });"_utf16);
    VERIFY(!no_body_json.is_error());
    EXPECT_EQ(client->m_gm_requests.size(), 8u);
    Web::Customization::ScriptWorld::dispatch_gm_message(*page, "xhr-response-type-token"sv, ""sv,
        xhr_terminal_event(client->m_gm_requests[7].request_id, "abort"sv));
    Web::HTML::perform_a_microtask_checkpoint();
    EXPECT(world_assertion_succeeds(*xhr_world, "noBodyJsonResponse.response === null && noBodyJsonResponse.responseText === null"sv));

    auto no_body_text = xhr_world->run("globalThis.noBodyTextResponse = undefined; GM.xmlHttpRequest({url: 'https://fixture.invalid/no-body-text', responseType: 'text'}).catch(value => { noBodyTextResponse = value; });"_utf16);
    VERIFY(!no_body_text.is_error());
    EXPECT_EQ(client->m_gm_requests.size(), 9u);
    Web::Customization::ScriptWorld::dispatch_gm_message(*page, "xhr-response-type-token"sv, ""sv,
        xhr_terminal_event(client->m_gm_requests[8].request_id, "error"sv));
    Web::HTML::perform_a_microtask_checkpoint();
    EXPECT(world_assertion_succeeds(*xhr_world, "noBodyTextResponse.response === '' && noBodyTextResponse.responseText === ''"sv));

    auto xhr_state2_request = xhr_world->run(R"~~~(
        globalThis.xhrState2Values = [];
        globalThis.xhrState2Result = null;
        GM.xmlHttpRequest({
            url: 'https://fixture.invalid/state2',
            onreadystatechange(response) {
                xhrState2Values.push([response.readyState, response.status, response.finalUrl, response.responseHeaders, response.responseText, response.loaded, response.total]);
            },
        }).then(response => { xhrState2Result = response; });)~~~"_utf16);
    VERIFY(!xhr_state2_request.is_error());
    EXPECT_EQ(client->m_gm_requests.size(), 10u);
    auto state2_request_id = client->m_gm_requests[9].request_id;
    Web::Customization::ScriptWorld::dispatch_gm_message(*page, "xhr-response-type-token"sv, ""sv, xhr_loadstart_event(state2_request_id));
    auto state2_headers = xhr_headers_received_event(state2_request_id, 200, "https://fixture.invalid/final"sv, "x-fixture: ready\r\ncontent-length: 4\r\n"sv);
    Web::Customization::ScriptWorld::dispatch_gm_message(*page, "xhr-response-type-token"sv, ""sv, state2_headers);
    Web::Customization::ScriptWorld::dispatch_gm_message(*page, "xhr-response-type-token"sv, ""sv, state2_headers);
    EXPECT(world_assertion_succeeds(*xhr_world, "JSON.stringify(xhrState2Values) === JSON.stringify([[1, 0, '', '', '', 0, 0], [2, 200, 'https://fixture.invalid/final', 'x-fixture: ready\\r\\ncontent-length: 4\\r\\n', '', 0, 4]])"sv));
    JsonObject progress;
    progress.set("type"sv, "xhr"sv);
    progress.set("requestId"sv, state2_request_id);
    progress.set("event"sv, "progress"sv);
    progress.set("readyState"sv, 3);
    progress.set("loaded"sv, 2);
    progress.set("total"sv, 4);
    Web::Customization::ScriptWorld::dispatch_gm_message(*page, "xhr-response-type-token"sv, ""sv, progress.serialized());
    EXPECT(world_assertion_succeeds(*xhr_world, "JSON.stringify(xhrState2Values.at(-1)) === JSON.stringify([3, 200, 'https://fixture.invalid/final', 'x-fixture: ready\\r\\ncontent-length: 4\\r\\n', '', 2, 4])"sv));
    Web::Customization::ScriptWorld::dispatch_gm_message(*page, "xhr-response-type-token"sv, ""sv,
        xhr_load_event(state2_request_id, "eA=="sv, "text/plain"sv));
    Web::HTML::perform_a_microtask_checkpoint();
    EXPECT(world_assertion_succeeds(*xhr_world, "xhrState2Result.responseText === 'x'"sv));

    // The broker can queue a successful completion before it sees the abort from the
    // headers callback. The userscript must receive one abort and none of the queued body.
    auto abort_race = xhr_world->run(R"~~~(
        globalThis.abortRaceEvents = [];
        const racingRequest = GM.xmlHttpRequest({
            url: 'https://fixture.invalid/abort-race',
            onreadystatechange(response) {
                abortRaceEvents.push('ready:' + response.readyState);
                if (response.readyState === 2)
                    racingRequest.abort();
            },
            onload() { abortRaceEvents.push('load'); },
            onabort(response) { abortRaceEvents.push('abort:' + response.status + ':' + response.responseText); },
            onloadend() { abortRaceEvents.push('end'); },
        });
        racingRequest.then(() => abortRaceEvents.push('resolved'), () => abortRaceEvents.push('rejected'));
    )~~~"_utf16);
    VERIFY(!abort_race.is_error() && abort_race.value());
    auto racing_request_id = client->m_gm_requests.last().request_id;
    Web::Customization::ScriptWorld::dispatch_gm_message(*page, "xhr-response-type-token"sv, ""sv,
        xhr_headers_received_event(racing_request_id, 200, "https://fixture.invalid/abort-race"sv, ""sv));
    Web::Customization::ScriptWorld::dispatch_gm_message(*page, "xhr-response-type-token"sv, ""sv,
        xhr_load_event(racing_request_id, "eA=="sv, "text/plain"sv));
    Web::Customization::ScriptWorld::dispatch_gm_message(*page, "xhr-response-type-token"sv, ""sv,
        xhr_terminal_event(racing_request_id, "abort"sv));
    Web::HTML::perform_a_microtask_checkpoint();
    EXPECT(world_assertion_succeeds(*xhr_world, "abortRaceEvents.join(',') === 'ready:2,ready:4,abort:0:,end,rejected'"sv));

    client->m_world->detach();
    EXPECT(client->m_world->run("1;"_utf16).is_error());
    client->m_second_world->detach();
    client->m_value_sibling_world->detach();
    client->m_value_reinstalled_world->detach();
    client->m_value_grant_matrix_world->detach();
    client->m_open_tab_options_world->detach();
    modern_dom_world->detach();
    legacy_dom_world->detach();
    clipboard_world->detach();
    inactive_cleanup_world->detach();
    notification_world->detach();
    xhr_world->detach();
}
