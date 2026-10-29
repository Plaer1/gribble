/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibCore/AnonymousBuffer.h>
#include <LibGC/CellAllocator.h>
#include <LibGfx/Palette.h>
#include <LibJS/Runtime/Realm.h>
#include <LibTest/TestCase.h>
#include <LibWeb/Bindings/MainThreadVM.h>
#include <LibWeb/Bindings/PrincipalHostDefined.h>
#include <LibWeb/CSS/CSSStyleProperties.h>
#include <LibWeb/CSS/StyleComputer.h>
#include <LibWeb/CSS/StyleEngineInput.h>
#include <LibWeb/CSS/StyleScope.h>
#include <LibWeb/CSS/StyleSheetState.h>
#include <LibWeb/DOM/AbstractElement.h>
#include <LibWeb/DOM/Document.h>
#include <LibWeb/DOM/Element.h>
#include <LibWeb/DOM/ElementFactory.h>
#include <LibWeb/HTML/HTMLElement.h>
#include <LibWeb/HTML/HTMLHeadElement.h>
#include <LibWeb/HTML/LocalTraversableNavigable.h>
#include <LibWeb/Loader/ContentBlocker.h>
#include <LibWeb/Namespace.h>
#include <LibWeb/Page/Page.h>
#include <LibWeb/Platform/FontPlugin.h>

using namespace Web;

namespace {

class TestPageClient final : public PageClient {
    GC_CELL(TestPageClient, PageClient);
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
    virtual CSS::PreferredColorScheme preferred_color_scheme() const override { return CSS::PreferredColorScheme::Auto; }
    virtual CSS::PreferredContrast preferred_contrast() const override { return CSS::PreferredContrast::Auto; }
    virtual CSS::PreferredMotion preferred_motion() const override { return CSS::PreferredMotion::NoPreference; }
    virtual size_t screen_count() const override { return 1; }
    virtual Queue<Web::QueuedInputEvent>& input_event_queue() override { VERIFY_NOT_REACHED(); }
    virtual void report_finished_handling_input_event(Web::PageId, u64, Web::EventResult) override { }
    virtual HTML::CrossProcessId allocate_cross_process_id() override { return { 1, m_next_cross_process_id++ }; }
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

struct TestDocument {
    GC::Ref<JS::Realm> realm;
    GC::Ref<TestPageClient> client;
    GC::Ref<Web::Page> page;
    GC::Ref<HTML::LocalTraversableNavigable> traversable;
    GC::Ref<DOM::Document> document;
};

static void install_font_plugin()
{
    static bool installed = [] {
        static Platform::FontPlugin font_plugin(false);
        Platform::FontPlugin::install(font_plugin);
        return true;
    }();
    VERIFY(installed);
}

static TestDocument create_document()
{
    install_font_plugin();
    auto realm = Bindings::create_a_principal_javascript_realm();
    auto& vm = Bindings::main_thread_vm();
    auto client = vm.heap().allocate<TestPageClient>();
    auto page = Page::create(client);
    client->m_page = page.ptr();
    auto traversable = HTML::LocalTraversableNavigable::create_a_new_top_level_traversable(page, nullptr, {});
    page->set_top_level_traversable(traversable);
    auto document = GC::Ref { *traversable->active_document() };
    if (!document->body())
        MUST(document->populate_with_html_head_and_body());
    return { realm, client, page, traversable, document };
}

}

static Vector<CSS::StyleSheetState*> collect_non_author_stylesheets(DOM::Document& document)
{
    Vector<CSS::StyleSheetState*> sheets;
    CSS::record_non_author_stylesheets(document);
    for (auto const& entry : document.style_computer().non_author_style_sheets())
        sheets.append(entry.sheet.ptr());
    return sheets;
}

static CSS::StyleScope::CustomizationUserStyleSheetInput style_sheet(StringView id, u32 revision, i64 order, Utf16String source)
{
    return {
        .installation_id = MUST(String::from_utf8(id.bytes())),
        .revision = revision,
        .order = order,
        .css_text = move(source),
    };
}

TEST_CASE(customization_sheets_are_attached_to_the_user_origin_in_stable_order)
{
    auto fixture = create_document();
    auto document = fixture.document;
    fixture.page->set_user_style("div { color: red; }"_utf16);
    auto advertisement = MUST(DOM::create_element(*document, "div"_utf16_fly_string, Namespace::HTML));
    advertisement->set_attribute("class"_fly_string, "advertisement"_utf16);
    MUST(document->body()->append_child(advertisement));
    auto& content_blocker = ContentBlocker::the();
    Vector<String> empty_blocking_rules;
    MUST(content_blocker.set_patterns(empty_blocking_rules));
    Vector<String> blocking_rules { "##.advertisement"_string };
    MUST(content_blocker.set_patterns(blocking_rules));
    ScopeGuard clear_blocker_rules = [&] { (void)content_blocker.set_patterns(empty_blocking_rules); };

    auto inputs = Vector<CSS::StyleScope::CustomizationUserStyleSheetInput> {
        style_sheet("later"sv, 1, 20, "div { color: blue; }"_utf16),
        style_sheet("earlier"sv, 1, 10, "div { color: green; }"_utf16),
    };
    MUST(document->style_scope().replace_customization_user_style_sheets(inputs));

    EXPECT(!document->content_blocker_style_sheet().is_empty());
    auto non_author_sheets = collect_non_author_stylesheets(*document);
    EXPECT(non_author_sheets.size() >= 3u);

    // The page's pre-existing user sheet remains first; customization sheets follow its source
    // and use deterministic order/ID sorting within their own User-origin collection.
    auto original_user_sheet_index = non_author_sheets.size() - 3;
    auto original_user_sheet = non_author_sheets[original_user_sheet_index];
    auto earlier_sheet = non_author_sheets[original_user_sheet_index + 1];
    auto later_sheet = non_author_sheets[original_user_sheet_index + 2];
    EXPECT_EQ(earlier_sheet->native_rules().size(), 1u);
    EXPECT_EQ(later_sheet->native_rules().size(), 1u);
    EXPECT(!document->style_scope().style_sheets().contains([&](auto const& sheet) { return sheet.ptr() == earlier_sheet; }));
    EXPECT(!document->style_scope().style_sheets().contains([&](auto const& sheet) { return sheet.ptr() == later_sheet; }));

    auto after_recording = collect_non_author_stylesheets(*document);
    EXPECT(!document->content_blocker_style_sheet().is_empty());
    EXPECT_EQ(after_recording[original_user_sheet_index], original_user_sheet);
    EXPECT_EQ(after_recording[original_user_sheet_index + 1], earlier_sheet);
    EXPECT_EQ(after_recording[original_user_sheet_index + 2], later_sheet);
}

TEST_CASE(customization_sheets_are_owned_by_one_document_scope)
{
    auto first_fixture = create_document();
    auto second_fixture = create_document();
    auto first = first_fixture.document;
    auto second = second_fixture.document;
    auto first_input = Vector<CSS::StyleScope::CustomizationUserStyleSheetInput> {
        style_sheet("same-id"sv, 1, 0, "div { color: red; }"_utf16),
    };
    auto second_input = Vector<CSS::StyleScope::CustomizationUserStyleSheetInput> {
        style_sheet("same-id"sv, 2, 0, "div { color: blue; }"_utf16),
    };
    MUST(first->style_scope().replace_customization_user_style_sheets(first_input));
    MUST(second->style_scope().replace_customization_user_style_sheets(second_input));

    auto first_user_sheets = collect_non_author_stylesheets(*first);
    auto second_user_sheets = collect_non_author_stylesheets(*second);
    EXPECT_NE(first_user_sheets.last(), second_user_sheets.last());
}

TEST_CASE(replacement_and_revision_checked_removal_are_atomic)
{
    auto fixture = create_document();
    auto document = fixture.document;
    auto initial = Vector<CSS::StyleScope::CustomizationUserStyleSheetInput> {
        style_sheet("stable"sv, 7, 0, "div { color: red; }"_utf16),
    };
    MUST(document->style_scope().replace_customization_user_style_sheets(initial));
    auto previous = collect_non_author_stylesheets(*document).last();

    auto invalid = Vector<CSS::StyleScope::CustomizationUserStyleSheetInput> {
        // A valid earlier row must not be parsed into a live StyleSheetState before a later
        // import is rejected: constructing such a state may start fetch work.
        style_sheet("candidate"sv, 1, 0, "div { background-image: url(https://example.test/image.png); }"_utf16),
        style_sheet("replacement"sv, 2, 1, "@import url(https://example.test/style.css);"_utf16),
    };
    EXPECT(document->style_scope().replace_customization_user_style_sheets(invalid).is_error());
    EXPECT_EQ(collect_non_author_stylesheets(*document).last(), previous);

    auto replacement = Vector<CSS::StyleScope::CustomizationUserStyleSheetInput> {
        style_sheet("stable"sv, 8, 0, "div { color: blue; }"_utf16),
    };
    MUST(document->style_scope().replace_customization_user_style_sheets(replacement));
    auto current = collect_non_author_stylesheets(*document).last();
    EXPECT_NE(current, previous);
    EXPECT(!document->style_scope().remove_customization_user_style_sheet("stable"sv, 7));
    EXPECT(document->style_scope().remove_customization_user_style_sheet("stable"sv, 8));
    auto after_removal = collect_non_author_stylesheets(*document);
    EXPECT(after_removal.is_empty() || after_removal.last() != current);
}

TEST_CASE(customization_user_origin_cascades_replacement_and_removal)
{
    auto fixture = create_document();
    auto& document = *fixture.document;
    auto target = MUST(DOM::create_element(document, "div"_utf16_fly_string, Namespace::HTML));
    MUST(document.body()->append_child(target));
    auto author_style = MUST(DOM::create_element(document, "style"_utf16_fly_string, Namespace::HTML));
    MUST(author_style->set_text_content("div { color: blue !important; }"_utf16));
    MUST(document.head()->append_child(author_style));

    auto computed_color = [&] {
        document.update_style();
        auto resolved = CSS::CSSStyleProperties::create_resolved_style(DOM::AbstractElement { *target });
        return resolved->get_property_value("color"_utf16_fly_string);
    };
    EXPECT_EQ(computed_color(), "rgb(0, 0, 255)"_utf16);

    auto red = Vector<CSS::StyleScope::CustomizationUserStyleSheetInput> {
        style_sheet("cascade"sv, 1, 0, "div { color: red !important; }"_utf16),
    };
    MUST(document.style_scope().replace_customization_user_style_sheets(red));
    EXPECT_EQ(computed_color(), "rgb(255, 0, 0)"_utf16);

    auto green = Vector<CSS::StyleScope::CustomizationUserStyleSheetInput> {
        style_sheet("cascade"sv, 2, 0, "div { color: green !important; }"_utf16),
    };
    MUST(document.style_scope().replace_customization_user_style_sheets(green));
    EXPECT_EQ(computed_color(), "rgb(0, 128, 0)"_utf16);

    EXPECT(document.style_scope().remove_customization_user_style_sheet("cascade"sv, 2));
    EXPECT_EQ(computed_color(), "rgb(0, 0, 255)"_utf16);
}
