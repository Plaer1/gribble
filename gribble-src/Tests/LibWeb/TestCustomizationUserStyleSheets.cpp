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
#include <LibURL/Parser.h>
#include <LibWeb/Bindings/MainThreadVM.h>
#include <LibWeb/HTML/Scripting/Environments.h>
#include <LibWeb/CSS/CSSStyleProperties.h>
#include <LibWeb/CSS/StyleComputer.h>
#include <LibWeb/CSS/StyleEngineInput.h>
#include <LibWeb/CSS/StyleScope.h>
#include <LibWeb/CSS/StyleSheetState.h>
#include <LibWeb/Customization/DocumentUserStyles.h>
#include <LibWeb/DOM/AbstractElement.h>
#include <LibWeb/DOM/Document.h>
#include <LibWeb/DOM/Element.h>
#include <LibWeb/DOM/ElementFactory.h>
#include <LibWeb/HTML/HTMLElement.h>
#include <LibWeb/HTML/HTMLHeadElement.h>
#include <LibWeb/HTML/LocalTraversableNavigable.h>
#include <LibFetch/Loader/ContentBlocker.h>
#include <LibWeb/Namespace.h>
#include <LibWeb/HTML/Window.h>
#include <LibWeb/Page/Page.h>
#include <LibWeb/Platform/FontPlugin.h>
#include <LibWebCommon/Customization/UserCSSResourcePolicy.h>

using namespace Web;

namespace {

void apply_user_styles_to_document(DOM::Document& document, Vector<Customization::UserStyleRecord> const& records)
{
    auto prepared = Customization::PreparedUserStyleSet::create(records);
    if (!prepared.is_error())
        prepared.value()->apply_to_document(document);
}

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
    auto& bootstrap = Bindings::create_a_window_for_testing();
    auto client = GC::Heap::the().allocate<TestPageClient>();
    auto page = Page::create(client);
    client->m_page = page.ptr();
    auto traversable = HTML::LocalTraversableNavigable::create_a_new_top_level_traversable(page, nullptr, {});
    page->set_top_level_traversable(traversable);
    auto document = GC::Ref { *traversable->active_document() };
    if (!document->body())
        MUST(document->populate_with_html_head_and_body());
    HTML::clean_up_after_running_script(bootstrap.relevant_settings_object());
    return { client, page, traversable, document };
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
    // Cosmetic rules are evaluated for website documents.
    document->set_url(URL::Parser::basic_parse("https://styles.example/"sv).release_value());
    fixture.page->set_user_style("div { color: red; }"_utf16);
    auto advertisement = MUST(DOM::create_element(*document, "div"_utf16_fly_string, Namespace::HTML));
    advertisement->set_attribute_value("class"_utf16_fly_string, "advertisement"_utf16);
    MUST(document->body()->append_child(advertisement));
    auto& content_blocker = ContentBlocker::the();
    Vector<String> empty_blocking_rules;
    MUST(content_blocker.set_patterns(empty_blocking_rules));
    Vector<String> blocking_rules { "##.advertisement"_string };
    MUST(content_blocker.set_patterns(blocking_rules));
    // This fixture mutates the process-wide blocker directly, so invalidate this page's
    // cached cosmetic sheet just as the normal PageHost policy-update path does.
    fixture.page->invalidate_user_style();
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

TEST_CASE(native_appearance_stylesheet_has_an_independent_user_origin_lifecycle)
{
    auto fixture = create_document();
    auto document = fixture.document;
    fixture.page->set_user_style("div { color: red; }"_utf16);
    auto custom = Vector<CSS::StyleScope::CustomizationUserStyleSheetInput> {
        style_sheet("preserved-custom"sv, 1, 0, "div { color: green; }"_utf16),
    };
    MUST(document->style_scope().replace_customization_user_style_sheets(custom));
    auto before = collect_non_author_stylesheets(*document);
    VERIFY(!before.is_empty());
    auto original_user_sheet = before.last();

    MUST(document->style_scope().set_native_appearance_user_style_sheet("div { color: blue !important; }"_utf16));
    auto with_appearance = collect_non_author_stylesheets(*document);
    EXPECT(with_appearance.size() >= before.size() + 1);
    EXPECT_EQ(with_appearance.last()->native_rules().size(), 1u);
    EXPECT(with_appearance.contains_slow(original_user_sheet));
    auto appearance_sheet = with_appearance.last();

    EXPECT(document->style_scope().set_native_appearance_user_style_sheet("@import url(https://example.test/should-not-fetch.css);"_utf16).is_error());
    auto after_rejected_import = collect_non_author_stylesheets(*document);
    EXPECT_EQ(after_rejected_import.last(), appearance_sheet);

    // A rejected customization batch shares the same import preflight and preserves both slots.
    auto rejected = Vector<CSS::StyleScope::CustomizationUserStyleSheetInput> {
        style_sheet("replacement"sv, 2, 0, "div { color: red; }"_utf16),
        style_sheet("escaped-import"sv, 1, 1, "@\\69mport url(https://example.test/should-not-fetch.css);"_utf16),
    };
    EXPECT(document->style_scope().replace_customization_user_style_sheets(rejected).is_error());
    auto after_rejected_batch = collect_non_author_stylesheets(*document);
    EXPECT_EQ(after_rejected_batch.last(), appearance_sheet);
    EXPECT(after_rejected_batch.contains_slow(original_user_sheet));

    MUST(document->style_scope().set_native_appearance_user_style_sheet({}));
    auto after_removal = collect_non_author_stylesheets(*document);
    EXPECT(!after_removal.contains_slow(appearance_sheet));
    EXPECT(after_removal.contains_slow(original_user_sheet));
}

TEST_CASE(native_appearance_style_limit_counts_utf8_bytes_for_supplementary_characters)
{
    auto fixture = create_document();
    auto& scope = fixture.document->style_scope();
    auto at_limit = Utf16String::repeated(0x1f600, 65536);
    EXPECT(!scope.set_native_appearance_user_style_sheet(at_limit.utf16_view()).is_error());
    auto over_limit = Utf16String::repeated(0x1f600, 65537);
    EXPECT(scope.set_native_appearance_user_style_sheet(over_limit.utf16_view()).is_error());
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

TEST_CASE(user_style_set_accepts_bounded_structured_variable_bindings)
{
    auto parsed = MUST(Customization::parse_user_style_set(
        R"({"version":1,"styles":[{"id":"style","revision":1,"order":0,"source":"a { color: var(--accent); }","variables":[{"name":"--accent","value":"red"}],"disabledHosts":["example.test"]}]})"sv));
    EXPECT_EQ(parsed.size(), 1u);
    EXPECT_EQ(parsed[0].variables.size(), 1u);
    EXPECT_EQ(parsed[0].variables[0].name, "--accent"_string);
    EXPECT_EQ(parsed[0].variables[0].value, "red"_string);
    EXPECT_EQ(parsed[0].disabled_hosts.size(), 1u);
    EXPECT_EQ(parsed[0].disabled_hosts[0], "example.test"_string);

    EXPECT(Customization::parse_user_style_set(
        R"({"version":1,"styles":[{"id":"style","revision":1,"order":0,"source":"a {}","variables":[{"name":"accent","value":"red"}]}]})"sv)
            .is_error());
    EXPECT(Customization::parse_user_style_set(
        R"({"version":1,"styles":[{"id":"style","revision":1,"order":0,"source":"a {}","variables":[],"disabledHosts":["*.example.test"]}]})"sv)
            .is_error());
}

TEST_CASE(user_style_image_capability_requires_exact_safe_png_value)
{
    auto safe_png = "url(\\\"data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGP4z8DwHwAFAAH/iZk9HQAAAABJRU5ErkJggg==\\\")"sv;
    auto encoded = MUST(String::formatted(
        R"({{"version":1,"styles":[{{"id":"image-style","revision":1,"order":0,"source":"div {{ background-image: var(--logo); }}","variables":[{{"name":"--logo","value":"{}","allowSafePngUrl":true}}]}}]}})"sv,
        safe_png));
    auto parsed = MUST(Customization::parse_user_style_set(encoded));
    VERIFY(parsed.size() == 1);
    VERIFY(parsed[0].variables.size() == 1);
    EXPECT(parsed[0].variables[0].allows_safe_png_url);

    auto external = MUST(String::formatted(
        R"json({{"version":1,"styles":[{{"id":"image-style","revision":1,"order":0,"source":"div {{ background-image: var(--logo); }}","variables":[{{"name":"--logo","value":"url(\"https://example.test/image.png\")","allowSafePngUrl":true}}]}}]}})json"sv));
    EXPECT(Customization::parse_user_style_set(external).is_error());
    auto unflagged = MUST(String::formatted(
        R"({{"version":1,"styles":[{{"id":"image-style","revision":1,"order":0,"source":"div {{ background-image: var(--logo); }}","variables":[{{"name":"--logo","value":"{}"}}]}}]}})"sv,
        safe_png));
    auto ordinary_binding = MUST(Customization::parse_user_style_set(unflagged));
    EXPECT(!ordinary_binding[0].variables[0].allows_safe_png_url);
}

TEST_CASE(user_style_site_veto_uses_each_document_exact_host_and_ignores_port)
{
    auto denied_fixture = create_document();
    auto& denied_document = *denied_fixture.document;
    denied_document.set_url(URL::Parser::basic_parse("https://example.test:8443/page"sv).release_value());
    denied_document.set_is_initial_about_blank(false);

    auto child_frame_fixture = create_document();
    auto& child_document = *child_frame_fixture.document;
    child_document.set_url(URL::Parser::basic_parse("https://child.example.test/page"sv).release_value());
    child_document.set_is_initial_about_blank(false);

    Vector<Customization::UserStyleRecord> records {
        {
            .installation_id = "site-veto-style"_string,
            .revision = 1,
            .order = 0,
            .source = "body { color: rgb(12, 34, 56); }"_string,
            .variables = {},
            .disabled_hosts = { "example.test"_string },
        },
    };
    auto denied_baseline = collect_non_author_stylesheets(denied_document).size();
    auto child_baseline = collect_non_author_stylesheets(child_document).size();

    auto prepared = MUST(Customization::PreparedUserStyleSet::create(move(records)));
    prepared->apply_to_document(denied_document);
    prepared->apply_to_document(child_document);
    prepared->apply_to_document(denied_document);

    EXPECT_EQ(collect_non_author_stylesheets(denied_document).size(), denied_baseline);
    EXPECT_EQ(collect_non_author_stylesheets(child_document).size(), child_baseline + 1);
}

TEST_CASE(prepared_user_style_selection_tracks_document_query_and_fragment)
{
    auto fixture = create_document();
    auto& document = *fixture.document;
    document.set_is_initial_about_blank(false);
    Vector<Customization::UserStyleRecord> records {
        {
            .installation_id = "exact-section"_string,
            .installation_incarnation = "first"_string,
            .revision = 1,
            .source = R"(@-moz-document url("https://example.test/p?q=1#blue") { body { color: blue; } })"_string,
        },
    };
    auto prepared = MUST(Customization::PreparedUserStyleSet::create(move(records)));
    auto check = [&](StringView url, size_t expected) {
        document.set_url(URL::Parser::basic_parse(url).release_value());
        bool reported = false;
        prepared->apply_to_document(document, [&](Vector<Customization::AppliedUserStyle> styles) {
            EXPECT_EQ(styles.size(), expected);
            if (!styles.is_empty())
                EXPECT_EQ(styles.first().installation_id, "exact-section"_string);
            reported = true;
        });
        EXPECT(reported);
    };
    check("https://example.test/p?q=1#blue"sv, 1);
    check("https://example.test/p?q=1#blue"sv, 1);
    check("https://example.test/p?q=1#red"sv, 0);
    check("https://example.test/p?q=2#blue"sv, 0);
    check("https://example.test/p?q=1#blue"sv, 1);
}

TEST_CASE(internal_documents_skip_customization_style_invalidation)
{
    auto fixture = create_document();
    auto& document = *fixture.document;
    document.set_url(URL::Parser::basic_parse("about:customization"sv).release_value());
    document.set_is_initial_about_blank(false);

    Vector<Customization::UserStyleRecord> records {
        {
            .installation_id = "internal-page-style"_string,
            .revision = 1,
            .order = 0,
            .source = "body { color: red; }"_string,
            .variables = {},
        },
    };
    auto const original_style_sheet_generation = document.style_sheet_set_generation();
    auto const original_style_environment_version = document.style_environment_version();

    apply_user_styles_to_document(document, records);

    EXPECT_EQ(document.style_sheet_set_generation(), original_style_sheet_generation);
    EXPECT_EQ(document.style_environment_version(), original_style_environment_version);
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

TEST_CASE(ast_usercss_variable_substitution_rejects_resource_payloads_before_sheet_construction)
{
    auto fixture = create_document();
    auto& document = *fixture.document;
    document.set_url(URL::Parser::basic_parse("https://example.test/"sv).release_value());
    auto baseline_sheets = collect_non_author_stylesheets(document);

    auto escaped_resource = Vector<Customization::UserStyleRecord> {
        {
            .installation_id = "stable"_string,
            .revision = 2,
            .order = 0,
            .source = "div { color: blue !important; background-image: var(--payload); }"_string,
            .variables = { { "--payload"_string, "u\\72l(https://example.test/image.png)"_string } },
        },
    };
    apply_user_styles_to_document(document, escaped_resource);

    // The final assembled CSS is rejected before parsing and adds no customization sheet.
    // Existing documents are not updated in place; reload applies the current accepted snapshot.
    EXPECT_EQ(collect_non_author_stylesheets(document), baseline_sheets);
}

TEST_CASE(metadata_usercss_variables_are_substituted_before_stylesheet_construction)
{
    auto fixture = create_document();
    auto& document = *fixture.document;
    document.set_url(URL::Parser::basic_parse("https://example.test/"sv).release_value());
    auto target = MUST(DOM::create_element(document, "div"_utf16_fly_string, Namespace::HTML));
    MUST(document.body()->append_child(target));

    Vector<Customization::UserStyleRecord> styles {
        {
            .installation_id = "literal-variable"_string,
            .revision = 1,
            .order = 0,
            .source = "div { color: var(--approved-color); }"_string,
            .variables = { { "--approved-color"_string, "rgb(12, 34, 56)"_string } },
        },
    };
    apply_user_styles_to_document(document, styles);
    document.update_style();
    auto resolved = CSS::CSSStyleProperties::create_resolved_style(DOM::AbstractElement { *target });
    EXPECT_EQ(resolved->get_property_value("color"_utf16_fly_string), "rgb(12, 34, 56)"_utf16);
}

TEST_CASE(validated_png_image_binding_passes_ast_then_final_resource_gate)
{
    auto fixture = create_document();
    auto& document = *fixture.document;
    document.set_url(URL::Parser::basic_parse("https://example.test/"sv).release_value());
    auto target = MUST(DOM::create_element(document, "div"_utf16_fly_string, Namespace::HTML));
    MUST(document.body()->append_child(target));

    auto encoded = MUST(String::formatted(
        R"json({{"version":1,"styles":[{{"id":"image-style","revision":1,"order":0,"source":"div {{ background-image: var(--logo); }}","variables":[{{"name":"--logo","value":"url(\"data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGP4z8DwHwAFAAH/iZk9HQAAAABJRU5ErkJggg==\")","allowSafePngUrl":true}}]}}]}})json"sv));
    auto styles = MUST(Customization::parse_user_style_set(encoded));
    apply_user_styles_to_document(document, styles);
    document.update_style();
    auto resolved = CSS::CSSStyleProperties::create_resolved_style(DOM::AbstractElement { *target });
    EXPECT(resolved->get_property_value("background-image"_utf16_fly_string).contains("data:image/png"_utf16_fly_string));

    auto external = Vector<Customization::UserStyleRecord> {
        {
            .installation_id = "external-image"_string,
            .revision = 1,
            .order = 0,
            .source = "div { background-image: var(--logo); }"_string,
            .variables = { { "--logo"_string, "url(\"https://example.test/no-request.png\")"_string, true } },
        },
    };
    auto last_good = collect_non_author_stylesheets(document);
    apply_user_styles_to_document(document, external);
    EXPECT_EQ(collect_non_author_stylesheets(document), last_good);
}

TEST_CASE(document_png_budget_rejects_whole_installation_without_phantom_charge)
{
    auto fixture = create_document();
    auto& document = *fixture.document;
    document.set_url(URL::Parser::basic_parse("https://example.test/"sv).release_value());
    auto target = MUST(DOM::create_element(document, "div"_utf16_fly_string, Namespace::HTML));
    target->set_attribute_value("class"_utf16_fly_string, "budget-probe"_utf16);
    MUST(document.body()->append_child(target));
    auto baseline_count = collect_non_author_stylesheets(document).size();

    auto append_repeated_png_declarations = [](size_t count) {
        StringBuilder source;
        for (size_t index = 0; index < count; ++index) {
            source.append(".budget-probe { background-image: url(\"data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGP4z8DwHwAFAAH/iZk9HQAAAABJRU5ErkJggg==\"); }\n"sv);
        }
        return MUST(source.to_string());
    };
    StringBuilder over_budget_source;
    over_budget_source.append(".budget-probe { --over-budget-marker: admitted !important; }\n"sv);
    over_budget_source.append(append_repeated_png_declarations(Customization::UserCSSResourceBudget::maximum_png_occurrences + 1));

    Vector<Customization::UserStyleRecord> styles {
        {
            .installation_id = "later-section-resource-failure"_string,
            .revision = 1,
            .order = 0,
            .source = "@-moz-document url-prefix(https://example.test/) { .budget-probe { --partial-installation-marker: bad !important; background-image: url(\"data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGP4z8DwHwAFAAH/iZk9HQAAAABJRU5ErkJggg==\"); } }\n@-moz-document url-prefix(https://example.test/) { .budget-probe { background-image: url(https://example.test/should-not-fetch.png); } }"_string,
            .variables = {},
        },
        {
            .installation_id = "over-budget"_string,
            .revision = 1,
            .order = 0,
            .source = MUST(over_budget_source.to_string()),
            .variables = {},
        },
        {
            .installation_id = "valid-after-rejection"_string,
            .revision = 1,
            .order = 1,
            .source = append_repeated_png_declarations(Customization::UserCSSResourceBudget::maximum_png_occurrences),
            .variables = {},
        },
        {
            .installation_id = "valid-color"_string,
            .revision = 1,
            .order = 2,
            .source = ".budget-probe { color: green !important; }"_string,
            .variables = {},
        },
    };

    apply_user_styles_to_document(document, styles);
    document.update_style();
    auto resolved = CSS::CSSStyleProperties::create_resolved_style(DOM::AbstractElement { *target });
    EXPECT_EQ(resolved->get_property_value("color"_utf16_fly_string), "rgb(0, 128, 0)"_utf16);
    EXPECT(resolved->get_property_value("background-image"_utf16_fly_string).contains("data:image/png"_utf16_fly_string));
    EXPECT(resolved->get_property_value("--over-budget-marker"_utf16_fly_string).is_empty());
    EXPECT(resolved->get_property_value("--partial-installation-marker"_utf16_fly_string).is_empty());
    EXPECT_EQ(collect_non_author_stylesheets(document).size(), baseline_count + 2);
}

TEST_CASE(document_png_budget_counts_only_matching_sections_and_resets_per_document)
{
    auto append_images = [](StringBuilder& builder, size_t count) {
        for (size_t index = 0; index < count; ++index)
            builder.append(".section-budget-probe { background-image: url(\"data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGP4z8DwHwAFAAH/iZk9HQAAAABJRU5ErkJggg==\"); }\n"sv);
    };

    StringBuilder source;
    source.append("@-moz-document url-prefix(https://example.test/) {\n"sv);
    append_images(source, Customization::UserCSSResourceBudget::maximum_png_occurrences + 1);
    source.append("}\n@-moz-document url-prefix(https://other.test/) {\n.section-budget-probe { color: green !important; }\n"sv);
    append_images(source, 1);
    source.append("}\n"sv);
    auto source_string = MUST(source.to_string());
    Vector<Customization::UserStyleRecord> styles {
        { .installation_id = "sections"_string, .revision = 1, .order = 0, .source = source_string, .variables = {} },
    };

    auto first_fixture = create_document();
    first_fixture.document->set_url(URL::Parser::basic_parse("https://other.test/page"sv).release_value());
    auto first_target = MUST(DOM::create_element(*first_fixture.document, "div"_utf16_fly_string, Namespace::HTML));
    first_target->set_attribute_value("class"_utf16_fly_string, "section-budget-probe"_utf16);
    MUST(first_fixture.document->body()->append_child(first_target));
    auto prepared = MUST(Customization::PreparedUserStyleSet::create(move(styles)));
    prepared->apply_to_document(*first_fixture.document);
    first_fixture.document->update_style();
    auto first_resolved = CSS::CSSStyleProperties::create_resolved_style(DOM::AbstractElement { *first_target });
    EXPECT_EQ(first_resolved->get_property_value("color"_utf16_fly_string), "rgb(0, 128, 0)"_utf16);
    EXPECT(first_resolved->get_property_value("background-image"_utf16_fly_string).contains("data:image/png"_utf16_fly_string));

    auto second_fixture = create_document();
    second_fixture.document->set_url(URL::Parser::basic_parse("https://other.test/page"sv).release_value());
    auto second_target = MUST(DOM::create_element(*second_fixture.document, "div"_utf16_fly_string, Namespace::HTML));
    second_target->set_attribute_value("class"_utf16_fly_string, "section-budget-probe"_utf16);
    MUST(second_fixture.document->body()->append_child(second_target));
    prepared->apply_to_document(*second_fixture.document);
    second_fixture.document->update_style();
    auto second_resolved = CSS::CSSStyleProperties::create_resolved_style(DOM::AbstractElement { *second_target });
    EXPECT_EQ(second_resolved->get_property_value("color"_utf16_fly_string), "rgb(0, 128, 0)"_utf16);
    EXPECT(second_resolved->get_property_value("background-image"_utf16_fly_string).contains("data:image/png"_utf16_fly_string));
}

TEST_CASE(document_png_budget_winner_uses_style_cascade_order_not_snapshot_order)
{
    auto fixture = create_document();
    auto& document = *fixture.document;
    document.set_url(URL::Parser::basic_parse("https://example.test/"sv).release_value());
    auto target = MUST(DOM::create_element(document, "div"_utf16_fly_string, Namespace::HTML));
    target->set_attribute_value("class"_utf16_fly_string, "order-budget-probe"_utf16);
    MUST(document.body()->append_child(target));

    auto make_source = [](StringView color, StringView marker) {
        StringBuilder source;
        source.append(".order-budget-probe { color: "sv);
        source.append(color);
        source.append(" !important; "sv);
        source.append(marker);
        source.append(": admitted !important; }\n"sv);
        for (size_t index = 0; index < Customization::UserCSSResourceBudget::maximum_png_occurrences; ++index)
            source.append(".order-budget-probe { background-image: url(\"data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGP4z8DwHwAFAAH/iZk9HQAAAABJRU5ErkJggg==\"); }\n"sv);
        return MUST(source.to_string());
    };

    // Snapshot order is deliberately reversed. Both styles have equal order, so the cascade's
    // documented installation-ID tiebreaker chooses `a-first` for the 128-occurrence budget.
    Vector<Customization::UserStyleRecord> reversed_records {
        { .installation_id = "z-second"_string, .revision = 1, .order = 0, .source = make_source("blue"sv, "--second-style"sv), .variables = {} },
        { .installation_id = "a-first"_string, .revision = 1, .order = 0, .source = make_source("green"sv, "--first-style"sv), .variables = {} },
    };
    apply_user_styles_to_document(document, reversed_records);
    document.update_style();
    auto resolved = CSS::CSSStyleProperties::create_resolved_style(DOM::AbstractElement { *target });
    EXPECT_EQ(resolved->get_property_value("color"_utf16_fly_string), "rgb(0, 128, 0)"_utf16);
    EXPECT_EQ(resolved->get_property_value("--first-style"_utf16_fly_string), "admitted"_utf16);
    EXPECT(resolved->get_property_value("--second-style"_utf16_fly_string).is_empty());
}

TEST_CASE(usercss_variable_ast_handles_nested_escaped_string_and_comment_cases)
{
    auto fixture = create_document();
    auto& document = *fixture.document;
    document.set_url(URL::Parser::basic_parse("https://example.test/"sv).release_value());
    auto target = MUST(DOM::create_element(document, "div"_utf16_fly_string, Namespace::HTML));
    MUST(document.body()->append_child(target));

    Vector<Customization::UserStyleRecord> styles {
        {
            .installation_id = "nested-variable"_string,
            .revision = 1,
            .order = 0,
            .source = "/* var(--missing) */ div { color: var(--outer, var(--missing)); border-color: var(--\\61 ccent); content: 'var(--missing)'; }"_string,
            .variables = {
                { "--outer"_string, "var(--inner)"_string },
                { "--inner"_string, "green"_string },
                { "--accent"_string, "rgb(1, 2, 3)"_string },
            },
        },
    };
    apply_user_styles_to_document(document, styles);
    document.update_style();
    auto resolved = CSS::CSSStyleProperties::create_resolved_style(DOM::AbstractElement { *target });
    EXPECT_EQ(resolved->get_property_value("color"_utf16_fly_string), "rgb(0, 128, 0)"_utf16);
    EXPECT_EQ(resolved->get_property_value("border-top-color"_utf16_fly_string), "rgb(1, 2, 3)"_utf16);
}

TEST_CASE(page_custom_properties_are_never_used_as_usercss_variable_bindings)
{
    auto fixture = create_document();
    auto& document = *fixture.document;
    document.set_url(URL::Parser::basic_parse("https://example.test/"sv).release_value());
    auto baseline_sheets = collect_non_author_stylesheets(document);

    Vector<Customization::UserStyleRecord> styles {
        {
            .installation_id = "unknown-page-variable"_string,
            .revision = 2,
            .order = 0,
            .source = "div { background-image: var(--page-image, none); }"_string,
            .variables = {},
        },
    };
    apply_user_styles_to_document(document, styles);
    EXPECT_EQ(collect_non_author_stylesheets(document), baseline_sheets);

    Vector<Customization::UserStyleRecord> malformed {
        {
            .installation_id = "malformed-residual-var"_string,
            .revision = 3,
            .order = 0,
            .source = "div { color: green; malformed ??? var(--page-image); }"_string,
            .variables = {},
        },
    };
    apply_user_styles_to_document(document, malformed);
    EXPECT_EQ(collect_non_author_stylesheets(document), baseline_sheets);
}

TEST_CASE(cyclic_usercss_variable_bindings_do_not_suppress_valid_styles)
{
    auto fixture = create_document();
    auto& document = *fixture.document;
    document.set_url(URL::Parser::basic_parse("https://example.test/"sv).release_value());
    auto target = MUST(DOM::create_element(document, "div"_utf16_fly_string, Namespace::HTML));
    MUST(document.body()->append_child(target));
    auto baseline_count = collect_non_author_stylesheets(document).size();
    Vector<Customization::UserStyleRecord> styles {
        {
            .installation_id = "stable"_string,
            .revision = 1,
            .order = 0,
            .source = "div { color: var(--a); }"_string,
            .variables = {
                { "--a"_string, "var(--b)"_string },
                { "--b"_string, "var(--a)"_string },
            },
        },
        {
            .installation_id = "valid-companion"_string,
            .revision = 1,
            .order = 1,
            .source = "div { color: green !important; }"_string,
            .variables = {},
        },
    };
    apply_user_styles_to_document(document, styles);

    document.update_style();
    auto resolved = CSS::CSSStyleProperties::create_resolved_style(DOM::AbstractElement { *target });
    EXPECT_EQ(resolved->get_property_value("color"_utf16_fly_string), "rgb(0, 128, 0)"_utf16);
    EXPECT_EQ(collect_non_author_stylesheets(document).size(), baseline_count + 1);
}

TEST_CASE(invalid_user_style_is_skipped_without_suppressing_valid_styles)
{
    auto fixture = create_document();
    auto& document = *fixture.document;
    document.set_url(URL::Parser::basic_parse("https://example.test/"sv).release_value());
    auto target = MUST(DOM::create_element(document, "div"_utf16_fly_string, Namespace::HTML));
    MUST(document.body()->append_child(target));

    auto baseline_count = collect_non_author_stylesheets(document).size();
    Vector<Customization::UserStyleRecord> styles {
        {
            .installation_id = "valid-style"_string,
            .revision = 1,
            .order = 0,
            .source = "div { color: green !important; }"_string,
            .variables = {},
        },
        {
            .installation_id = "resource-bearing-style"_string,
            .revision = 1,
            .order = 1,
            .source = "div { background-image: url(https://example.test/should-not-fetch.png); }"_string,
            .variables = {},
        },
    };

    apply_user_styles_to_document(document, styles);
    document.update_style();
    auto resolved = CSS::CSSStyleProperties::create_resolved_style(DOM::AbstractElement { *target });
    EXPECT_EQ(resolved->get_property_value("color"_utf16_fly_string), "rgb(0, 128, 0)"_utf16);

    auto sheets = collect_non_author_stylesheets(document);
    EXPECT_EQ(sheets.size(), baseline_count + 1);
}

TEST_CASE(global_user_style_snapshot_failure_preserves_previous_set)
{
    auto fixture = create_document();
    auto& document = *fixture.document;
    document.set_url(URL::Parser::basic_parse("https://example.test/"sv).release_value());
    auto target = MUST(DOM::create_element(document, "div"_utf16_fly_string, Namespace::HTML));
    MUST(document.body()->append_child(target));

    Vector<Customization::UserStyleRecord> initial {
        {
            .installation_id = "stable"_string,
            .revision = 1,
            .order = 0,
            .source = "div { color: green !important; }"_string,
            .variables = {},
        },
    };
    apply_user_styles_to_document(document, initial);
    auto previous_sheet = collect_non_author_stylesheets(document).last();

    // Duplicate installation identities make the snapshot ambiguous and reject it in full,
    // even though the first record would otherwise be a valid update.
    Vector<Customization::UserStyleRecord> duplicate_ids {
        {
            .installation_id = "stable"_string,
            .revision = 2,
            .order = 0,
            .source = "div { color: blue !important; }"_string,
            .variables = {},
        },
        {
            .installation_id = "stable"_string,
            .revision = 3,
            .order = 1,
            .source = "div { color: red !important; }"_string,
            .variables = {},
        },
    };
    apply_user_styles_to_document(document, duplicate_ids);

    EXPECT_EQ(collect_non_author_stylesheets(document).last(), previous_sheet);
    document.update_style();
    auto resolved = CSS::CSSStyleProperties::create_resolved_style(DOM::AbstractElement { *target });
    EXPECT_EQ(resolved->get_property_value("color"_utf16_fly_string), "rgb(0, 128, 0)"_utf16);
}
