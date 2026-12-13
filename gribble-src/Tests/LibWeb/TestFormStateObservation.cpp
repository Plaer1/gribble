/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibCore/AnonymousBuffer.h>
#include <LibGfx/Palette.h>
#include <LibTest/TestCase.h>
#include <LibURL/Host.h>
#include <LibURL/Origin.h>
#include <LibURL/Parser.h>
#include <LibWeb/Bindings/MainThreadVM.h>
#include <LibWeb/Bindings/Testing.h>
#include <LibWeb/HTML/Scripting/ClassicScript.h>
#include <LibWeb/HTML/Scripting/Environments.h>
#include <LibWeb/DOM/Document.h>
#include <LibWeb/DOM/ElementFactory.h>
#include <LibWeb/FileAPI/File.h>
#include <LibWeb/FileAPI/FileList.h>
#include <LibWeb/HTML/FormStateObservation.h>
#include <LibWeb/HTML/HTMLInputElement.h>
#include <LibWeb/HTML/HTMLOptionElement.h>
#include <LibWeb/HTML/HTMLSelectElement.h>
#include <LibWeb/HTML/HTMLTextAreaElement.h>
#include <LibWeb/HTML/LocalTraversableNavigable.h>
#include <LibWeb/HTML/Window.h>
#include <LibWeb/Page/Page.h>
#include <LibWeb/Platform/FontPlugin.h>

using namespace Web;
using namespace Web::HTML;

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
    virtual HTML::CrossProcessId allocate_cross_process_id() override { return { 1, m_next_id++ }; }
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
    u64 m_next_id { 1 };
};

GC_DEFINE_ALLOCATOR(TestPageClient);

struct Fixture {
    GC::Ref<TestPageClient> client;
    GC::Ref<Page> page;
    GC::Ref<HTML::LocalTraversableNavigable> traversable;
    GC::Ref<DOM::Document> document;
};

static Fixture make_fixture()
{
    static bool font_installed = [] {
        static Platform::FontPlugin plugin(false);
        Platform::FontPlugin::install(plugin);
        return true;
    }();
    VERIFY(font_installed);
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

// Exercise IDL setters in the document realm so the controls acquire their normal dirty flags.
static void edit_control(DOM::Element& control, Utf16String const& script)
{
    auto& settings = control.document().relevant_settings_object();
    Bindings::define_global_for_testing(settings, "testControl"_utf16_fly_string, control);
    VERIFY(Bindings::evaluate_script_for_testing(settings, script).type != Bindings::ScriptResultForTesting::Type::Throw);
}

static FormStateObservation::ExpectedDocument expected_document(DOM::Document const& document)
{
    return {
        .id = document.id(),
        .url = document.url(),
        .origin = document.origin(),
    };
}

}

TEST_CASE(dirty_and_reverted_text_and_checkedness_are_observed_without_serializing_defaults)
{
    auto fixture = make_fixture();
    auto& document = *fixture.document;
    auto input_node = MUST(DOM::create_element(document, "input"_utf16_fly_string, Namespace::HTML));
    auto& input = as<HTMLInputElement>(*input_node);
    input.set_attribute_value("value"_utf16_fly_string, "initial"_utf16);
    MUST(input.set_value("changed"_utf16));
    MUST(input.set_value("initial"_utf16));
    MUST(document.body()->append_child(input_node));

    auto checkbox_node = MUST(DOM::create_element(document, "input"_utf16_fly_string, Namespace::HTML));
    auto& checkbox = as<HTMLInputElement>(*checkbox_node);
    checkbox.set_attribute_value("type"_utf16_fly_string, "checkbox"_utf16);
    edit_control(checkbox, "testControl.checked = true"_utf16);
    MUST(document.body()->append_child(checkbox_node));

    auto radio_node = MUST(DOM::create_element(document, "input"_utf16_fly_string, Namespace::HTML));
    auto& radio = as<HTMLInputElement>(*radio_node);
    radio.set_attribute_value("type"_utf16_fly_string, "radio"_utf16);
    edit_control(radio, "testControl.checked = true"_utf16);
    MUST(document.body()->append_child(radio_node));

    auto textarea_node = MUST(DOM::create_element(document, "textarea"_utf16_fly_string, Namespace::HTML));
    auto& textarea = as<HTMLTextAreaElement>(*textarea_node);
    edit_control(textarea, "testControl.setRangeText('draft', 0, 0)"_utf16);
    MUST(document.body()->append_child(textarea_node));

    auto observation = FormStateObservation::observe(document, document.id());
    EXPECT_EQ(observation.status, FormStateObservation::Status::Complete);
    EXPECT(observation.has_dirty_fields);
    EXPECT_EQ(observation.fields.size(), 4u);
    EXPECT_EQ(observation.fields[0].kind, FormStateObservation::Kind::TextValue);
    EXPECT_EQ(observation.fields[0].value, "initial"_utf16);
    EXPECT_EQ(observation.fields[1].kind, FormStateObservation::Kind::Checkedness);
    EXPECT(observation.fields[1].checked);
    EXPECT_EQ(observation.fields[2].kind, FormStateObservation::Kind::Checkedness);
    EXPECT(observation.fields[2].checked);
    EXPECT_EQ(observation.fields[3].kind, FormStateObservation::Kind::TextValue);
    EXPECT_EQ(observation.fields[3].value, "draft"_utf16);
    auto activity = FormStateObservation::observe_activity(document, document.id(), {});
    EXPECT_EQ(activity.status, FormStateObservation::Status::Complete);
    EXPECT(activity.has_dirty_fields);
}

TEST_CASE(single_pass_form_candidate_captures_dirty_text_radio_group_and_select_state)
{
    auto fixture = make_fixture();
    auto& document = *fixture.document;

    auto text_node = MUST(DOM::create_element(document, "input"_utf16_fly_string, Namespace::HTML));
    auto& text = as<HTMLInputElement>(*text_node);
    text.set_attribute_value("value"_utf16_fly_string, "default"_utf16);
    MUST(text.set_value("private candidate"_utf16));
    MUST(text.set_value("default"_utf16));
    MUST(document.body()->append_child(text_node));

    auto radio_a_node = MUST(DOM::create_element(document, "input"_utf16_fly_string, Namespace::HTML));
    auto& radio_a = as<HTMLInputElement>(*radio_a_node);
    radio_a.set_attribute_value("type"_utf16_fly_string, "radio"_utf16);
    radio_a.set_attribute_value("name"_utf16_fly_string, "choice"_utf16);
    edit_control(radio_a, "testControl.checked = true"_utf16);
    MUST(document.body()->append_child(radio_a_node));
    auto radio_b_node = MUST(DOM::create_element(document, "input"_utf16_fly_string, Namespace::HTML));
    auto& radio_b = as<HTMLInputElement>(*radio_b_node);
    radio_b.set_attribute_value("type"_utf16_fly_string, "radio"_utf16);
    radio_b.set_attribute_value("name"_utf16_fly_string, "choice"_utf16);
    MUST(document.body()->append_child(radio_b_node));

    auto select_node = MUST(DOM::create_element(document, "select"_utf16_fly_string, Namespace::HTML));
    auto& select = as<HTMLSelectElement>(*select_node);
    select.set_attribute_value("multiple"_utf16_fly_string, ""_utf16);
    for (size_t index = 0; index < 3; ++index) {
        auto option_node = MUST(DOM::create_element(document, "option"_utf16_fly_string, Namespace::HTML));
        auto& option = as<HTMLOptionElement>(*option_node);
        MUST(option.set_text_content("label"_utf16));
        MUST(select.append_child(option_node));
        if (index == 2)
            option_set_selected(option, true);
    }
    MUST(document.body()->append_child(select_node));

    auto capture = FormStateObservation::capture_state(document, expected_document(document), {});
    EXPECT_EQ(capture.status, FormStateObservation::Status::Complete);
    ASSERT(capture.controls.size() == 4u);
    EXPECT_EQ(capture.controls[0].disposition, Web::HTML::FormStructureObservation::StateDisposition::SavedField);
    ASSERT(capture.controls[0].state.has_value());
    EXPECT_EQ(capture.controls[0].state->value.value(), "default"_utf16);
    EXPECT_EQ(capture.controls[1].disposition, Web::HTML::FormStructureObservation::StateDisposition::SavedField);
    ASSERT(capture.controls[1].state.has_value());
    EXPECT(capture.controls[1].state->checked);
    EXPECT_EQ(capture.controls[1].witness.radio_group_member_count, 2u);
    EXPECT_EQ(capture.controls[2].disposition, Web::HTML::FormStructureObservation::StateDisposition::SavedField);
    ASSERT(capture.controls[2].state.has_value());
    EXPECT(!capture.controls[2].state->checked);
    EXPECT_EQ(capture.controls[2].witness.radio_group_member_count, 2u);
    EXPECT_EQ(capture.controls[3].disposition, Web::HTML::FormStructureObservation::StateDisposition::SavedField);
    ASSERT(capture.controls[3].state.has_value());
    ASSERT(capture.controls[3].state->selected_option_indexes.size() == 1u);
    EXPECT_EQ(capture.controls[3].state->selected_option_indexes[0], 2u);
}

TEST_CASE(structural_roster_ignores_stateless_form_associated_images_but_rejects_unknown_controls)
{
    auto fixture = make_fixture();
    auto& document = *fixture.document;
    auto form = MUST(DOM::create_element(document, "form"_utf16_fly_string, Namespace::HTML));
    auto image = MUST(DOM::create_element(document, "img"_utf16_fly_string, Namespace::HTML));
    image->set_attribute_value("name"_utf16_fly_string, "legacyImage"_utf16);
    MUST(form->append_child(image));
    MUST(document.body()->append_child(form));

    auto image_roster = FormStateObservation::observe_structure(document, expected_document(document));
    EXPECT_EQ(image_roster.status, FormStateObservation::Status::Complete);
    EXPECT(image_roster.controls.is_empty());

    auto button = MUST(DOM::create_element(document, "button"_utf16_fly_string, Namespace::HTML));
    MUST(document.body()->append_child(button));
    auto button_roster = FormStateObservation::observe_structure(document, expected_document(document));
    EXPECT_EQ(button_roster.status, FormStateObservation::Status::Unsupported);
    EXPECT_EQ(button_roster.unsupported_reason, FormStateObservation::UnsupportedReason::UnsupportedFormControl);
    EXPECT(button_roster.controls.is_empty());
}

TEST_CASE(form_candidate_rejects_sensitive_state_atomically)
{
    auto fixture = make_fixture();
    auto& document = *fixture.document;
    auto input_node = MUST(DOM::create_element(document, "input"_utf16_fly_string, Namespace::HTML));
    MUST(as<HTMLInputElement>(*input_node).set_value("ordinary value"_utf16));
    MUST(document.body()->append_child(input_node));
    auto password_node = MUST(DOM::create_element(document, "input"_utf16_fly_string, Namespace::HTML));
    auto& password = as<HTMLInputElement>(*password_node);
    password.set_attribute_value("type"_utf16_fly_string, "password"_utf16);
    MUST(password.set_value("do not expose"_utf16));
    MUST(document.body()->append_child(password_node));

    auto capture = FormStateObservation::capture_state(document, expected_document(document), {});
    EXPECT_EQ(capture.status, FormStateObservation::Status::Unsupported);
    EXPECT(capture.controls.is_empty());
}

TEST_CASE(form_candidate_preflights_value_length_and_textarea_newline_normalization)
{
    auto fixture = make_fixture();
    auto& document = *fixture.document;
    auto textarea_node = MUST(DOM::create_element(document, "textarea"_utf16_fly_string, Namespace::HTML));
    auto& textarea = as<HTMLTextAreaElement>(*textarea_node);
    edit_control(textarea, "testControl.setRangeText('a\\r\\nb', 0, 0)"_utf16);
    MUST(document.body()->append_child(textarea_node));
    auto preflight_length = textarea.api_value_length_without_allocation();
    EXPECT_EQ(preflight_length, textarea.value().length_in_code_units());
    FormStateObservation::Limits exact_limit;
    exact_limit.max_value_code_units = preflight_length;
    auto exact_candidate = FormStateObservation::capture_state(document, expected_document(document), exact_limit);
    EXPECT_EQ(exact_candidate.status, FormStateObservation::Status::Complete);

    auto large_fixture = make_fixture();
    auto input_node = MUST(DOM::create_element(*large_fixture.document, "input"_utf16_fly_string, Namespace::HTML));
    MUST(as<HTMLInputElement>(*input_node).set_value("large"_utf16));
    MUST(large_fixture.document->body()->append_child(input_node));
    FormStateObservation::Limits small_limit;
    small_limit.max_value_code_units = 4;
    auto over_limit = FormStateObservation::capture_state(*large_fixture.document, expected_document(*large_fixture.document), small_limit);
    EXPECT_EQ(over_limit.status, FormStateObservation::Status::LimitExceeded);
    EXPECT(over_limit.controls.is_empty());
}

TEST_CASE(activity_summary_reports_only_status_and_dirty_bit)
{
    auto clean_fixture = make_fixture();
    auto clean = FormStateObservation::observe_activity(*clean_fixture.document, clean_fixture.document->id(), {});
    EXPECT_EQ(clean.status, FormStateObservation::Status::Complete);
    EXPECT(!clean.has_dirty_fields);

    auto dirty_fixture = make_fixture();
    auto input_node = MUST(DOM::create_element(*dirty_fixture.document, "input"_utf16_fly_string, Namespace::HTML));
    MUST(as<HTMLInputElement>(*input_node).set_value("private form value"_utf16));
    MUST(dirty_fixture.document->body()->append_child(input_node));
    auto dirty = FormStateObservation::observe_activity(*dirty_fixture.document, dirty_fixture.document->id(), {});
    EXPECT_EQ(dirty.status, FormStateObservation::Status::Complete);
    EXPECT(dirty.has_dirty_fields);

    auto password_fixture = make_fixture();
    auto password_node = MUST(DOM::create_element(*password_fixture.document, "input"_utf16_fly_string, Namespace::HTML));
    auto& password = as<HTMLInputElement>(*password_node);
    password.set_attribute_value("type"_utf16_fly_string, "password"_utf16);
    MUST(password.set_value("password secret"_utf16));
    MUST(password_fixture.document->body()->append_child(password_node));
    auto protected_summary = FormStateObservation::observe_activity(*password_fixture.document, password_fixture.document->id(), {});
    EXPECT_EQ(protected_summary.status, FormStateObservation::Status::Unsupported);
    EXPECT_EQ(protected_summary.unsupported_reason, FormStateObservation::UnsupportedReason::PasswordChanged);
    EXPECT(!protected_summary.has_dirty_fields);
}

TEST_CASE(select_selection_is_reported_by_option_index)
{
    auto fixture = make_fixture();
    auto& document = *fixture.document;
    auto select_node = MUST(DOM::create_element(document, "select"_utf16_fly_string, Namespace::HTML));
    auto& select = as<HTMLSelectElement>(*select_node);
    for (size_t index = 0; index < 3; ++index) {
        auto option_node = MUST(DOM::create_element(document, "option"_utf16_fly_string, Namespace::HTML));
        auto& option = as<HTMLOptionElement>(*option_node);
        MUST(option.set_text_content(index == 1 ? "secret-label"_utf16 : "label"_utf16));
        if (index == 1)
            option_set_selected(option, true);
        MUST(select.append_child(option_node));
    }
    MUST(document.body()->append_child(select_node));

    auto observation = FormStateObservation::observe(document, document.id());
    EXPECT_EQ(observation.status, FormStateObservation::Status::Complete);
    EXPECT_EQ(observation.fields.size(), 1u);
    EXPECT_EQ(observation.fields[0].kind, FormStateObservation::Kind::SelectSelection);
    EXPECT_EQ(observation.fields[0].selected_option_indexes.size(), 1u);
    EXPECT_EQ(observation.fields[0].selected_option_indexes[0], 1u);
    EXPECT(observation.fields[0].value.is_empty());
    auto activity = FormStateObservation::observe_activity(document, document.id(), {});
    EXPECT_EQ(activity.status, FormStateObservation::Status::Complete);
    EXPECT(activity.has_dirty_fields);
}

TEST_CASE(password_file_and_contenteditable_state_fail_closed_without_values)
{
    auto fixture = make_fixture();
    auto& document = *fixture.document;
    auto password_node = MUST(DOM::create_element(document, "input"_utf16_fly_string, Namespace::HTML));
    auto& password = as<HTMLInputElement>(*password_node);
    password.set_attribute_value("type"_utf16_fly_string, "password"_utf16);
    MUST(password.set_value("private-secret"_utf16));
    MUST(document.body()->append_child(password_node));
    auto observation = FormStateObservation::observe(document, document.id());
    EXPECT_EQ(observation.status, FormStateObservation::Status::Unsupported);
    EXPECT_EQ(observation.unsupported_reason, FormStateObservation::UnsupportedReason::PasswordChanged);
    EXPECT(observation.fields.is_empty());

    auto file_fixture = make_fixture();
    auto file_node = MUST(DOM::create_element(*file_fixture.document, "input"_utf16_fly_string, Namespace::HTML));
    auto& file = as<HTMLInputElement>(*file_node);
    file.set_attribute_value("type"_utf16_fly_string, "file"_utf16);
    auto selected_files = FileAPI::FileList::create();
    selected_files->add_file(FileAPI::File::create({}, "private-path-name.txt"_utf16, "text/plain"_utf16));
    file.set_files(selected_files);
    MUST(file_fixture.document->body()->append_child(file_node));
    auto file_observation = FormStateObservation::observe(*file_fixture.document, file_fixture.document->id());
    EXPECT_EQ(file_observation.status, FormStateObservation::Status::Unsupported);
    EXPECT_EQ(file_observation.unsupported_reason, FormStateObservation::UnsupportedReason::FileSelection);
    EXPECT(file_observation.fields.is_empty());

    auto editable_fixture = make_fixture();
    auto editable = MUST(DOM::create_element(*editable_fixture.document, "div"_utf16_fly_string, Namespace::HTML));
    editable->set_attribute_value("contenteditable"_utf16_fly_string, "true"_utf16);
    MUST(editable_fixture.document->body()->append_child(editable));
    auto editable_observation = FormStateObservation::observe(*editable_fixture.document, editable_fixture.document->id());
    EXPECT_EQ(editable_observation.status, FormStateObservation::Status::Unsupported);
    EXPECT_EQ(editable_observation.unsupported_reason, FormStateObservation::UnsupportedReason::EditableContent);
    auto editable_roster = FormStateObservation::observe_structure(*editable_fixture.document, expected_document(*editable_fixture.document));
    EXPECT_EQ(editable_roster.status, FormStateObservation::Status::Unsupported);
    EXPECT_EQ(editable_roster.unsupported_reason, FormStateObservation::UnsupportedReason::EditableContent);
}

TEST_CASE(password_and_file_sensitivity_survive_type_changes_cloning_and_reset)
{
    auto password_fixture = make_fixture();
    auto password_node = MUST(DOM::create_element(*password_fixture.document, "input"_utf16_fly_string, Namespace::HTML));
    auto& password = as<HTMLInputElement>(*password_node);
    password.set_attribute_value("type"_utf16_fly_string, "password"_utf16);
    MUST(password.set_value("sensitive-value"_utf16));
    password.set_attribute_value("type"_utf16_fly_string, "text"_utf16);

    auto password_clone_node = MUST(password.clone_node());
    auto& password_clone = as<HTMLInputElement>(*password_clone_node);
    password_clone.set_attribute_value("type"_utf16_fly_string, "text"_utf16);
    edit_control(password_clone, R"({
        const form = document.createElement("form");
        form.appendChild(testControl);
        form.reset();
        testControl.remove();
    })"_utf16);
    MUST(password_fixture.document->body()->append_child(password_clone_node));
    auto password_observation = FormStateObservation::observe(*password_fixture.document, password_fixture.document->id());
    EXPECT_EQ(password_observation.status, FormStateObservation::Status::Unsupported);
    EXPECT_EQ(password_observation.unsupported_reason, FormStateObservation::UnsupportedReason::PasswordChanged);
    EXPECT(password_observation.fields.is_empty());

    auto file_fixture = make_fixture();
    auto file_node = MUST(DOM::create_element(*file_fixture.document, "input"_utf16_fly_string, Namespace::HTML));
    auto& file = as<HTMLInputElement>(*file_node);
    file.set_attribute_value("type"_utf16_fly_string, "file"_utf16);
    auto selected_files = FileAPI::FileList::create();
    selected_files->add_file(FileAPI::File::create({}, "private-path-name.txt"_utf16, "text/plain"_utf16));
    file.set_files(selected_files);
    file.set_attribute_value("type"_utf16_fly_string, "text"_utf16);
    MUST(file_fixture.document->body()->append_child(file_node));
    auto file_observation = FormStateObservation::observe(*file_fixture.document, file_fixture.document->id());
    EXPECT_EQ(file_observation.status, FormStateObservation::Status::Unsupported);
    EXPECT_EQ(file_observation.unsupported_reason, FormStateObservation::UnsupportedReason::FileSelection);
    EXPECT(file_observation.fields.is_empty());
}

TEST_CASE(select_option_enumeration_obeys_the_collector_node_budget)
{
    auto fixture = make_fixture();
    auto select_node = MUST(DOM::create_element(*fixture.document, "select"_utf16_fly_string, Namespace::HTML));
    auto& select = as<HTMLSelectElement>(*select_node);
    for (size_t index = 0; index < 10'000; ++index) {
        auto option_node = MUST(DOM::create_element(*fixture.document, "option"_utf16_fly_string, Namespace::HTML));
        MUST(select.append_child(option_node));
    }
    MUST(fixture.document->body()->append_child(select_node));

    auto limits = FormStateObservation::Limits { .max_nodes = 32 };
    auto observation = FormStateObservation::observe(*fixture.document, fixture.document->id(), limits);
    EXPECT_EQ(observation.status, FormStateObservation::Status::LimitExceeded);
    EXPECT(observation.fields.is_empty());
}

TEST_CASE(document_identity_and_limits_are_checked_atomically)
{
    auto fixture = make_fixture();
    auto mismatch = FormStateObservation::observe(*fixture.document, HTML::CrossProcessId { 99, 99 });
    EXPECT_EQ(mismatch.status, FormStateObservation::Status::DocumentMismatch);
    EXPECT(mismatch.fields.is_empty());

    auto node = MUST(DOM::create_element(*fixture.document, "input"_utf16_fly_string, Namespace::HTML));
    auto& input = as<HTMLInputElement>(*node);
    MUST(input.set_value("value"_utf16));
    MUST(fixture.document->body()->append_child(node));
    auto limits = FormStateObservation::Limits { .max_nodes = 1 };
    auto limited = FormStateObservation::observe(*fixture.document, fixture.document->id(), limits);
    EXPECT_EQ(limited.status, FormStateObservation::Status::LimitExceeded);
    EXPECT(limited.fields.is_empty());
}

TEST_CASE(form_associated_custom_elements_are_unsupported)
{
    auto fixture = make_fixture();
    auto& document = *fixture.document;
    auto script = HTML::ClassicScript::create("form-observation.js"sv, "customElements.define('x-observed-control', class extends HTMLElement { static formAssociated = true; }); document.body.appendChild(document.createElement('x-observed-control'));"_utf16, document.relevant_settings_object(), document.base_url());
    VERIFY(script->run());

    auto observation = FormStateObservation::observe(document, document.id());
    EXPECT_EQ(observation.status, FormStateObservation::Status::Unsupported);
    EXPECT_EQ(observation.unsupported_reason, FormStateObservation::UnsupportedReason::FormAssociatedCustomElement);
    EXPECT(observation.fields.is_empty());
    auto roster = FormStateObservation::observe_structure(document, expected_document(document));
    EXPECT_EQ(roster.status, FormStateObservation::Status::Unsupported);
    EXPECT_EQ(roster.unsupported_reason, FormStateObservation::UnsupportedReason::FormAssociatedCustomElement);
    EXPECT(roster.controls.is_empty());
}

TEST_CASE(structural_roster_rejects_author_shadow_trees)
{
    auto fixture = make_fixture();
    auto host = MUST(DOM::create_element(*fixture.document, "div"_utf16_fly_string, Namespace::HTML));
    MUST(fixture.document->body()->append_child(host));
    auto shadow_root = MUST(host->attach_shadow({ .mode = Bindings::ShadowRootMode::Open }));
    auto hidden_control = MUST(DOM::create_element(*fixture.document, "input"_utf16_fly_string, Namespace::HTML));
    MUST(shadow_root->append_child(hidden_control));

    auto roster = FormStateObservation::observe_structure(*fixture.document, expected_document(*fixture.document));
    EXPECT_EQ(roster.status, FormStateObservation::Status::Unsupported);
    EXPECT_EQ(roster.unsupported_reason, FormStateObservation::UnsupportedReason::AuthorShadowTree);
    EXPECT(roster.controls.is_empty());
}

TEST_CASE(structural_roster_radio_groups_respect_actual_form_owners)
{
    auto fixture = make_fixture();
    auto add_radio = [&](DOM::Element& form, Utf16String id) {
        auto radio = MUST(DOM::create_element(*fixture.document, "input"_utf16_fly_string, Namespace::HTML));
        auto& input = as<HTMLInputElement>(*radio);
        input.set_attribute_value("type"_utf16_fly_string, "radio"_utf16);
        input.set_attribute_value("name"_utf16_fly_string, "choice"_utf16);
        input.set_attribute_value("id"_utf16_fly_string, id);
        MUST(form.append_child(radio));
    };
    auto first_form = MUST(DOM::create_element(*fixture.document, "form"_utf16_fly_string, Namespace::HTML));
    add_radio(*first_form, "first-radio"_utf16);
    add_radio(*first_form, "second-radio"_utf16);
    MUST(fixture.document->body()->append_child(first_form));
    auto second_form = MUST(DOM::create_element(*fixture.document, "form"_utf16_fly_string, Namespace::HTML));
    add_radio(*second_form, "separate-form-radio"_utf16);
    MUST(fixture.document->body()->append_child(second_form));

    auto roster = FormStateObservation::observe_structure(*fixture.document, expected_document(*fixture.document));
    EXPECT_EQ(roster.status, FormStateObservation::Status::Complete);
    EXPECT_EQ(roster.controls.size(), 3u);
    EXPECT_EQ(roster.controls[0].kind, FormControlKind::Radio);
    EXPECT(roster.controls[0].radio_group_first_member_tree_order_index.has_value());
    EXPECT_EQ(roster.controls[0].radio_group_first_member_tree_order_index.value(), roster.controls[0].tree_order_index);
    EXPECT_EQ(roster.controls[0].radio_group_first_member_tree_order_index, roster.controls[1].radio_group_first_member_tree_order_index);
    EXPECT_EQ(roster.controls[0].radio_group_member_count, 2u);
    EXPECT_EQ(roster.controls[1].radio_group_member_count, 2u);
    EXPECT(roster.controls[2].radio_group_first_member_tree_order_index.has_value());
    EXPECT(roster.controls[2].radio_group_first_member_tree_order_index != roster.controls[0].radio_group_first_member_tree_order_index);
    EXPECT_EQ(roster.controls[2].radio_group_member_count, 1u);
}

TEST_CASE(structural_roster_contains_supported_controls_and_option_witnesses_without_current_values)
{
    auto fixture = make_fixture();
    auto& document = *fixture.document;

    auto input_node = MUST(DOM::create_element(document, "input"_utf16_fly_string, Namespace::HTML));
    auto& input = as<HTMLInputElement>(*input_node);
    input.set_attribute_value("value"_utf16_fly_string, "private-current-value"_utf16);
    MUST(input.set_value("private-current-value"_utf16));
    input.set_attribute_value("name"_utf16_fly_string, "query"_utf16);
    MUST(document.body()->append_child(input_node));

    auto select_node = MUST(DOM::create_element(document, "select"_utf16_fly_string, Namespace::HTML));
    auto& select = as<HTMLSelectElement>(*select_node);
    select.set_attribute_value("multiple"_utf16_fly_string, ""_utf16);
    auto option_node = MUST(DOM::create_element(document, "option"_utf16_fly_string, Namespace::HTML));
    auto& option = as<HTMLOptionElement>(*option_node);
    option.set_attribute_value("value"_utf16_fly_string, "static-option-value"_utf16);
    option.set_attribute_value("label"_utf16_fly_string, "static-label"_utf16);
    MUST(select.append_child(option_node));
    auto empty_value_option = MUST(DOM::create_element(document, "option"_utf16_fly_string, Namespace::HTML));
    as<HTMLOptionElement>(*empty_value_option).set_attribute_value("value"_utf16_fly_string, ""_utf16);
    MUST(select.append_child(empty_value_option));
    MUST(document.body()->append_child(select_node));

    auto roster = FormStateObservation::observe_structure(document, expected_document(document));
    EXPECT_EQ(roster.status, FormStateObservation::Status::Complete);
    EXPECT_EQ(roster.document_id, document.id());
    EXPECT_EQ(roster.document_url, document.url());
    EXPECT(roster.document_origin.has_value());
    EXPECT_EQ(roster.document_origin.value(), document.origin());
    EXPECT_EQ(roster.controls.size(), 2u);
    EXPECT_EQ(roster.controls[0].kind, FormControlKind::TextInput);
    EXPECT_EQ(roster.controls[0].element.local_name, "input"_utf16);
    EXPECT_EQ(roster.controls[0].element.name_attribute.value(), "query"_utf16);
    EXPECT(!roster.controls[0].element.child_node_path.is_empty());
    EXPECT_EQ(roster.controls[1].kind, FormControlKind::SelectMultiple);
    EXPECT(roster.controls[1].element.multiple_attribute);
    EXPECT_EQ(roster.controls[1].options.size(), 2u);
    EXPECT_EQ(roster.controls[1].options[0].child_node_path, Vector<u32> { 0 });
    EXPECT_EQ(roster.controls[1].options[0].value_attribute.value(), "static-option-value"_utf16);
    EXPECT_EQ(roster.controls[1].options[0].label_attribute.value(), "static-label"_utf16);
    EXPECT(roster.controls[1].options[0].value_attribute.has_value());
    EXPECT(roster.controls[1].options[1].value_attribute.has_value());
    EXPECT(roster.controls[1].options[1].value_attribute->is_empty());
    EXPECT(!roster.controls[1].options[1].label_attribute.has_value());

    // StructuralRoster has no current-value or checked/selected-state fields.
    auto value_observation = FormStateObservation::observe(document, document.id());
    EXPECT_EQ(value_observation.fields.size(), 1u);
    EXPECT_EQ(value_observation.fields[0].value, "private-current-value"_utf16);
}

TEST_CASE(structural_witness_preserves_utf16_code_units_and_absent_autocomplete)
{
    auto fixture = make_fixture();
    auto node = MUST(DOM::create_element(*fixture.document, "input"_utf16_fly_string, Namespace::HTML));
    auto& input = as<HTMLInputElement>(*node);
    char16_t lone_surrogate[] { 0xd800 };
    input.set_attribute_value("id"_utf16_fly_string, Utf16String::from_utf16({ lone_surrogate, 1 }));
    MUST(fixture.document->body()->append_child(node));

    auto roster = FormStateObservation::observe_structure(*fixture.document, expected_document(*fixture.document));
    EXPECT_EQ(roster.status, FormStateObservation::Status::Complete);
    EXPECT(roster.controls[0].element.id_attribute.has_value());
    EXPECT_EQ(roster.controls[0].element.id_attribute->length_in_code_units(), 1u);
    EXPECT_EQ(roster.controls[0].element.id_attribute->code_unit_at(0), 0xd800);
    EXPECT(!roster.controls[0].element.autocomplete_attribute.has_value());
}

TEST_CASE(structural_roster_requires_exact_document_id_url_and_origin)
{
    auto fixture = make_fixture();
    auto expected = expected_document(*fixture.document);

    auto wrong_id = expected;
    wrong_id.id.local_id++;
    EXPECT_EQ(FormStateObservation::observe_structure(*fixture.document, wrong_id).status, FormStateObservation::Status::DocumentMismatch);

    auto stale_url_fixture = make_fixture();
    auto stale_url_expectation = expected_document(*stale_url_fixture.document);
    stale_url_fixture.document->set_url(URL::Parser::basic_parse("https://different.example/path"sv).release_value());
    EXPECT_EQ(FormStateObservation::observe_structure(*stale_url_fixture.document, stale_url_expectation).status, FormStateObservation::Status::DocumentMismatch);

    auto stale_origin_fixture = make_fixture();
    auto stale_origin_expectation = expected_document(*stale_origin_fixture.document);
    stale_origin_fixture.document->set_origin(URL::Origin::create_opaque());
    EXPECT_EQ(FormStateObservation::observe_structure(*stale_origin_fixture.document, stale_origin_expectation).status, FormStateObservation::Status::DocumentMismatch);

    auto invalid_expected = expected;
    invalid_expected.id = {};
    EXPECT_EQ(FormStateObservation::observe_structure(*fixture.document, invalid_expected).status, FormStateObservation::Status::DocumentMismatch);
}

TEST_CASE(structural_roster_rejects_sensitive_controls_and_fails_atomically_on_limits)
{
    auto password_fixture = make_fixture();
    auto password_node = MUST(DOM::create_element(*password_fixture.document, "input"_utf16_fly_string, Namespace::HTML));
    as<HTMLInputElement>(*password_node).set_attribute_value("type"_utf16_fly_string, "password"_utf16);
    MUST(password_fixture.document->body()->append_child(password_node));
    auto password_roster = FormStateObservation::observe_structure(*password_fixture.document, expected_document(*password_fixture.document));
    EXPECT_EQ(password_roster.status, FormStateObservation::Status::Unsupported);
    EXPECT_EQ(password_roster.unsupported_reason, FormStateObservation::UnsupportedReason::PasswordControl);
    EXPECT(password_roster.controls.is_empty());

    auto file_fixture = make_fixture();
    auto file_node = MUST(DOM::create_element(*file_fixture.document, "input"_utf16_fly_string, Namespace::HTML));
    as<HTMLInputElement>(*file_node).set_attribute_value("type"_utf16_fly_string, "file"_utf16);
    MUST(file_fixture.document->body()->append_child(file_node));
    auto file_roster = FormStateObservation::observe_structure(*file_fixture.document, expected_document(*file_fixture.document));
    EXPECT_EQ(file_roster.status, FormStateObservation::Status::Unsupported);
    EXPECT_EQ(file_roster.unsupported_reason, FormStateObservation::UnsupportedReason::FileControl);
    EXPECT(file_roster.controls.is_empty());

    auto limited_fixture = make_fixture();
    for (size_t index = 0; index < 2; ++index) {
        auto node = MUST(DOM::create_element(*limited_fixture.document, "input"_utf16_fly_string, Namespace::HTML));
        MUST(limited_fixture.document->body()->append_child(node));
    }
    auto control_limited = FormStateObservation::observe_structure(*limited_fixture.document, expected_document(*limited_fixture.document), { .max_structural_controls = 1 });
    EXPECT_EQ(control_limited.status, FormStateObservation::Status::LimitExceeded);
    EXPECT(control_limited.controls.is_empty());

    auto option_fixture = make_fixture();
    auto select_node = MUST(DOM::create_element(*option_fixture.document, "select"_utf16_fly_string, Namespace::HTML));
    auto& select = as<HTMLSelectElement>(*select_node);
    for (size_t index = 0; index < 2; ++index) {
        auto option = MUST(DOM::create_element(*option_fixture.document, "option"_utf16_fly_string, Namespace::HTML));
        MUST(select.append_child(option));
    }
    MUST(option_fixture.document->body()->append_child(select_node));
    auto options_limited = FormStateObservation::observe_structure(*option_fixture.document, expected_document(*option_fixture.document), { .max_options_per_select = 1 });
    EXPECT_EQ(options_limited.status, FormStateObservation::Status::LimitExceeded);
    EXPECT(options_limited.controls.is_empty());

    auto output_limited = FormStateObservation::observe_structure(*limited_fixture.document, expected_document(*limited_fixture.document), { .max_total_structural_code_units = 1 });
    EXPECT_EQ(output_limited.status, FormStateObservation::Status::LimitExceeded);
    EXPECT(output_limited.controls.is_empty());
}

TEST_CASE(structural_roster_input_type_budget_is_counted_once_at_exact_limit)
{
    auto fixture = make_fixture();
    auto input_node = MUST(DOM::create_element(*fixture.document, "input"_utf16_fly_string, Namespace::HTML));
    MUST(fixture.document->body()->append_child(input_node));

    auto baseline = FormStateObservation::observe_structure(*fixture.document, expected_document(*fixture.document));
    EXPECT_EQ(baseline.status, FormStateObservation::Status::Complete);
    VERIFY(baseline.controls.size() == 1u);
    auto const& witness = baseline.controls[0].element;
    auto exact_budget = witness.local_name.length_in_code_units()
        + witness.namespace_uri.value().length_in_code_units()
        + witness.input_type.value().length_in_code_units();
    auto exact = FormStateObservation::observe_structure(*fixture.document, expected_document(*fixture.document), { .max_total_structural_code_units = exact_budget });
    EXPECT_EQ(exact.status, FormStateObservation::Status::Complete);
    EXPECT_EQ(exact.controls.size(), 1u);
}

TEST_CASE(structural_roster_accepts_exact_input_type_code_unit_budget)
{
    auto fixture = make_fixture();
    auto input_node = MUST(DOM::create_element(*fixture.document, "input"_utf16_fly_string, Namespace::HTML));
    MUST(fixture.document->body()->append_child(input_node));
    auto baseline = FormStateObservation::observe_structure(*fixture.document, expected_document(*fixture.document));
    EXPECT_EQ(baseline.status, FormStateObservation::Status::Complete);
    VERIFY(baseline.controls.size() == 1u);
    auto const& witness = baseline.controls[0].element;
    auto exact_budget = witness.local_name.length_in_code_units()
        + witness.namespace_uri.value().length_in_code_units()
        + witness.input_type.value().length_in_code_units();
    auto exact = FormStateObservation::observe_structure(*fixture.document, expected_document(*fixture.document), { .max_total_structural_code_units = exact_budget });
    EXPECT_EQ(exact.status, FormStateObservation::Status::Complete);
    EXPECT_EQ(exact.controls.size(), 1u);
}

TEST_CASE(structural_roster_preflights_origin_size_before_serializing)
{
    auto expect_exact_bound = [](URL::Origin origin) {
        auto fixture = make_fixture();
        fixture.document->set_origin(origin);
        auto expected = expected_document(*fixture.document);
        auto serialized_origin = expected.origin.serialize();
        auto limits = FormStateObservation::Limits {};
        limits.max_identity_bytes = serialized_origin.bytes().size();
        auto exact = FormStateObservation::observe_structure(*fixture.document, expected, limits);
        EXPECT_EQ(exact.status, FormStateObservation::Status::Complete);
        --limits.max_identity_bytes;
        auto one_over = FormStateObservation::observe_structure(*fixture.document, expected, limits);
        EXPECT_EQ(one_over.status, FormStateObservation::Status::LimitExceeded);
        EXPECT(one_over.controls.is_empty());
    };

    URL::Host ipv4_host { URL::Host::VariantType { AK::IPv4Address { 127, 0, 0, 1 } } };
    expect_exact_bound(URL::Origin { Optional<String> { "http"_string }, ipv4_host, {} });

    URL::Host ipv6_host { URL::Host::VariantType { AK::IPv6Address::loopback() } };
    expect_exact_bound(URL::Origin { Optional<String> { "https"_string }, ipv6_host, {} });

    URL::Host short_port_host { "x"_string };
    expect_exact_bound(URL::Origin { Optional<String> { "https"_string }, short_port_host, Optional<u16> { 7 } });
}

TEST_CASE(sensitive_autocomplete_tokens_are_rejected_before_values_are_collected)
{
    static constexpr Array sensitive_tokens {
        u"CURRENT-PASSWORD"sv,
        u"section-login new-password"sv,
        u"section-login one-time-code"sv,
        u"username"sv,
        u"SECTION-ADDRESS cc-HONORIFIC-PREFIX"sv,
        u"billing cc-HONORIFIC-SUFFIX"sv,
        u"cc-number"sv,
        u"cc-csc"sv,
        u"transaction-amount"sv,
    };

    for (auto const& autocomplete : sensitive_tokens) {
        auto fixture = make_fixture();
        auto& document = *fixture.document;
        auto ordinary_node = MUST(DOM::create_element(document, "input"_utf16_fly_string, Namespace::HTML));
        auto& ordinary = as<HTMLInputElement>(*ordinary_node);
        MUST(ordinary.set_value("ordinary-before-secret"_utf16));
        MUST(document.body()->append_child(ordinary_node));

        auto sensitive_node = MUST(DOM::create_element(document, "input"_utf16_fly_string, Namespace::HTML));
        auto& sensitive = as<HTMLInputElement>(*sensitive_node);
        sensitive.set_attribute_value("autocomplete"_utf16_fly_string, Utf16String::from_utf16(autocomplete));
        MUST(sensitive.set_value("do-not-return-this"_utf16));
        MUST(document.body()->append_child(sensitive_node));

        auto observation = FormStateObservation::observe(document, document.id());
        EXPECT_EQ(observation.status, FormStateObservation::Status::Unsupported);
        EXPECT_EQ(observation.unsupported_reason, FormStateObservation::UnsupportedReason::SensitiveAutocomplete);
        EXPECT(observation.fields.is_empty());
        auto activity = FormStateObservation::observe_activity(document, document.id(), {});
        EXPECT_EQ(activity.status, FormStateObservation::Status::Unsupported);
        EXPECT_EQ(activity.unsupported_reason, FormStateObservation::UnsupportedReason::SensitiveAutocomplete);
        EXPECT(!activity.has_dirty_fields);

        auto roster = FormStateObservation::observe_structure(document, expected_document(document));
        EXPECT_EQ(roster.status, FormStateObservation::Status::Unsupported);
        EXPECT_EQ(roster.unsupported_reason, FormStateObservation::UnsupportedReason::SensitiveAutocomplete);
        EXPECT(roster.controls.is_empty());
    }
}

TEST_CASE(sensitive_autocomplete_is_checked_for_textarea_and_select)
{
    auto textarea_fixture = make_fixture();
    auto textarea_node = MUST(DOM::create_element(*textarea_fixture.document, "textarea"_utf16_fly_string, Namespace::HTML));
    auto& textarea = as<HTMLTextAreaElement>(*textarea_node);
    textarea.set_attribute_value("autocomplete"_utf16_fly_string, "section-a CC-HONORIFIC-PREFIX"_utf16);
    edit_control(textarea, "testControl.setRangeText('private-textarea-value', 0, 0)"_utf16);
    MUST(textarea_fixture.document->body()->append_child(textarea_node));
    auto textarea_observation = FormStateObservation::observe(*textarea_fixture.document, textarea_fixture.document->id());
    EXPECT_EQ(textarea_observation.status, FormStateObservation::Status::Unsupported);
    EXPECT_EQ(textarea_observation.unsupported_reason, FormStateObservation::UnsupportedReason::SensitiveAutocomplete);
    EXPECT(textarea_observation.fields.is_empty());
    auto textarea_activity = FormStateObservation::observe_activity(*textarea_fixture.document, textarea_fixture.document->id(), {});
    EXPECT_EQ(textarea_activity.status, FormStateObservation::Status::Unsupported);
    EXPECT_EQ(textarea_activity.unsupported_reason, FormStateObservation::UnsupportedReason::SensitiveAutocomplete);
    auto textarea_roster = FormStateObservation::observe_structure(*textarea_fixture.document, expected_document(*textarea_fixture.document));
    EXPECT_EQ(textarea_roster.status, FormStateObservation::Status::Unsupported);
    EXPECT(textarea_roster.controls.is_empty());

    auto select_fixture = make_fixture();
    auto select_node = MUST(DOM::create_element(*select_fixture.document, "select"_utf16_fly_string, Namespace::HTML));
    auto& select = as<HTMLSelectElement>(*select_node);
    select.set_attribute_value("autocomplete"_utf16_fly_string, "billing cc-HONORIFIC-SUFFIX"_utf16);
    auto option_node = MUST(DOM::create_element(*select_fixture.document, "option"_utf16_fly_string, Namespace::HTML));
    option_set_selected(as<HTMLOptionElement>(*option_node), true);
    MUST(select.append_child(option_node));
    MUST(select_fixture.document->body()->append_child(select_node));
    auto select_observation = FormStateObservation::observe(*select_fixture.document, select_fixture.document->id());
    EXPECT_EQ(select_observation.status, FormStateObservation::Status::Unsupported);
    EXPECT_EQ(select_observation.unsupported_reason, FormStateObservation::UnsupportedReason::SensitiveAutocomplete);
    EXPECT(select_observation.fields.is_empty());
    auto select_activity = FormStateObservation::observe_activity(*select_fixture.document, select_fixture.document->id(), {});
    EXPECT_EQ(select_activity.status, FormStateObservation::Status::Unsupported);
    EXPECT_EQ(select_activity.unsupported_reason, FormStateObservation::UnsupportedReason::SensitiveAutocomplete);
    auto select_roster = FormStateObservation::observe_structure(*select_fixture.document, expected_document(*select_fixture.document));
    EXPECT_EQ(select_roster.status, FormStateObservation::Status::Unsupported);
    EXPECT(select_roster.controls.is_empty());
}

TEST_CASE(autocomplete_token_scanning_obeys_limits_and_clears_prior_output)
{
    auto fixture = make_fixture();
    auto& document = *fixture.document;
    auto ordinary_node = MUST(DOM::create_element(document, "input"_utf16_fly_string, Namespace::HTML));
    MUST(as<HTMLInputElement>(*ordinary_node).set_value("draft"_utf16));
    MUST(document.body()->append_child(ordinary_node));
    auto long_attribute_node = MUST(DOM::create_element(document, "input"_utf16_fly_string, Namespace::HTML));
    as<HTMLInputElement>(*long_attribute_node).set_attribute_value("autocomplete"_utf16_fly_string, Utf16String::repeated('x', 64));
    MUST(document.body()->append_child(long_attribute_node));

    auto value_limited = FormStateObservation::observe(document, document.id(), { .max_value_code_units = 32 });
    EXPECT_EQ(value_limited.status, FormStateObservation::Status::LimitExceeded);
    EXPECT(value_limited.fields.is_empty());

    auto structural_limited = FormStateObservation::observe_structure(document, expected_document(document), { .max_total_structural_code_units = 32 });
    EXPECT_EQ(structural_limited.status, FormStateObservation::Status::LimitExceeded);
    EXPECT(structural_limited.controls.is_empty());
}

TEST_CASE(structural_roster_preflights_large_dom_attributes_before_copy)
{
    constexpr size_t budget = 16;
    auto large_value = Utf16String::repeated('x', budget + 1);

    auto id_fixture = make_fixture();
    auto first_node = MUST(DOM::create_element(*id_fixture.document, "input"_utf16_fly_string, Namespace::HTML));
    MUST(id_fixture.document->body()->append_child(first_node));
    auto oversized_id_node = MUST(DOM::create_element(*id_fixture.document, "input"_utf16_fly_string, Namespace::HTML));
    as<HTMLInputElement>(*oversized_id_node).set_attribute_value("id"_utf16_fly_string, large_value);
    MUST(id_fixture.document->body()->append_child(oversized_id_node));
    auto id_result = FormStateObservation::observe_structure(*id_fixture.document, expected_document(*id_fixture.document), { .max_total_structural_code_units = budget });
    EXPECT_EQ(id_result.status, FormStateObservation::Status::LimitExceeded);
    EXPECT(id_result.controls.is_empty());

    auto autocomplete_fixture = make_fixture();
    auto oversized_autocomplete_node = MUST(DOM::create_element(*autocomplete_fixture.document, "input"_utf16_fly_string, Namespace::HTML));
    as<HTMLInputElement>(*oversized_autocomplete_node).set_attribute_value("autocomplete"_utf16_fly_string, large_value);
    MUST(autocomplete_fixture.document->body()->append_child(oversized_autocomplete_node));
    auto autocomplete_result = FormStateObservation::observe_structure(*autocomplete_fixture.document, expected_document(*autocomplete_fixture.document), { .max_total_structural_code_units = budget });
    EXPECT_EQ(autocomplete_result.status, FormStateObservation::Status::LimitExceeded);
    EXPECT(autocomplete_result.controls.is_empty());

    auto option_fixture = make_fixture();
    auto select_node = MUST(DOM::create_element(*option_fixture.document, "select"_utf16_fly_string, Namespace::HTML));
    auto option_node = MUST(DOM::create_element(*option_fixture.document, "option"_utf16_fly_string, Namespace::HTML));
    as<HTMLOptionElement>(*option_node).set_attribute_value("label"_utf16_fly_string, large_value);
    MUST(as<HTMLSelectElement>(*select_node).append_child(option_node));
    MUST(option_fixture.document->body()->append_child(select_node));
    auto option_result = FormStateObservation::observe_structure(*option_fixture.document, expected_document(*option_fixture.document), { .max_total_structural_code_units = budget });
    EXPECT_EQ(option_result.status, FormStateObservation::Status::LimitExceeded);
    EXPECT(option_result.controls.is_empty());
}

TEST_CASE(structural_roster_enforces_an_aggregate_option_cap_across_selects)
{
    auto fixture = make_fixture();
    auto& document = *fixture.document;
    for (size_t index = 0; index < 2; ++index) {
        auto select_node = MUST(DOM::create_element(document, "select"_utf16_fly_string, Namespace::HTML));
        auto option_node = MUST(DOM::create_element(document, "option"_utf16_fly_string, Namespace::HTML));
        as<HTMLOptionElement>(*option_node).set_attribute_value("value"_utf16_fly_string, Utf16String::from_utf8("option"sv));
        MUST(as<HTMLSelectElement>(*select_node).append_child(option_node));
        MUST(document.body()->append_child(select_node));
    }
    auto limited = FormStateObservation::observe_structure(document, expected_document(document), { .max_total_structural_options = 1 });
    EXPECT_EQ(limited.status, FormStateObservation::Status::LimitExceeded);
    EXPECT(limited.controls.is_empty());

    auto exact = FormStateObservation::observe_structure(document, expected_document(document), { .max_total_structural_options = 2 });
    EXPECT_EQ(exact.status, FormStateObservation::Status::Complete);
    EXPECT_EQ(exact.controls.size(), 2u);
}

TEST_CASE(hidden_and_button_like_input_types_fail_closed)
{
    static constexpr Array unsupported_types {
        u"hidden"sv,
        u"submit"sv,
        u"image"sv,
        u"reset"sv,
        u"button"sv,
    };
    for (auto const& type : unsupported_types) {
        auto fixture = make_fixture();
        auto& document = *fixture.document;
        auto input_node = MUST(DOM::create_element(document, "input"_utf16_fly_string, Namespace::HTML));
        auto& input = as<HTMLInputElement>(*input_node);
        input.set_attribute_value("type"_utf16_fly_string, type);
        MUST(input.set_value("mutable-control-value"_utf16));
        MUST(document.body()->append_child(input_node));

        auto observation = FormStateObservation::observe(document, document.id());
        EXPECT_EQ(observation.status, FormStateObservation::Status::Unsupported);
        EXPECT_EQ(observation.unsupported_reason, FormStateObservation::UnsupportedReason::UnsupportedInputType);
        EXPECT(observation.fields.is_empty());
        auto roster = FormStateObservation::observe_structure(document, expected_document(document));
        EXPECT_EQ(roster.status, FormStateObservation::Status::Unsupported);
        EXPECT_EQ(roster.unsupported_reason, FormStateObservation::UnsupportedReason::UnsupportedInputType);
        EXPECT(roster.controls.is_empty());
    }
}

TEST_CASE(structural_input_type_support_is_an_explicit_reviewed_allowlist)
{
    static constexpr Array supported_types {
        u"text"sv,
        u"search"sv,
        u"tel"sv,
        u"url"sv,
        u"email"sv,
        u"date"sv,
        u"month"sv,
        u"week"sv,
        u"time"sv,
        u"datetime-local"sv,
        u"number"sv,
        u"range"sv,
        u"color"sv,
    };
    for (auto const& type : supported_types) {
        auto fixture = make_fixture();
        auto input_node = MUST(DOM::create_element(*fixture.document, "input"_utf16_fly_string, Namespace::HTML));
        as<HTMLInputElement>(*input_node).set_attribute_value("type"_utf16_fly_string, type);
        MUST(fixture.document->body()->append_child(input_node));
        auto roster = FormStateObservation::observe_structure(*fixture.document, expected_document(*fixture.document));
        EXPECT_EQ(roster.status, FormStateObservation::Status::Complete);
        EXPECT_EQ(roster.controls.size(), 1u);
        EXPECT_EQ(roster.controls[0].element.input_type.value(), type);
        EXPECT_EQ(FormStateObservation::observe(*fixture.document, fixture.document->id()).status, FormStateObservation::Status::Complete);
    }
}
