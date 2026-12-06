/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/StringBuilder.h>
#include <AK/JsonArray.h>
#include <AK/JsonParser.h>
#include <AK/JsonValue.h>
#include <LibJS/Runtime/AbstractOperations.h>
#include <LibJS/Runtime/FunctionObject.h>
#include <LibJS/Runtime/NativeFunction.h>
#include <LibJS/Runtime/PrimitiveString.h>
#include <LibJS/Runtime/VM.h>
#include <LibWeb/ContentBlocking/CosmeticScripts.h>
#include <LibWeb/ContentBlocking/DocumentCosmeticRuntime.h>
#include <LibWeb/Customization/ScriptWorld.h>
#include <LibWeb/DOM/Document.h>
#include <LibWeb/HTML/Scripting/ClassicScript.h>
#include <LibWeb/HTML/HTMLScriptElement.h>
#include <LibWeb/HTML/Scripting/TemporaryExecutionContext.h>
#include <LibFetch/Loader/ContentBlocker.h>
#include <LibWeb/Page/Page.h>

namespace Web::ContentBlocking {

GC_DEFINE_ALLOCATOR(DocumentCosmeticRuntime);

static constexpr size_t maximum_picked_selector_bytes = 1024;
static constexpr size_t maximum_pre_execution_script_text_filters = 32;
static constexpr size_t maximum_pre_execution_script_text_filter_bytes = 8192;
static constexpr size_t maximum_pre_execution_script_text_filter_bytes_each = 256;
static constexpr size_t maximum_pre_execution_script_text_source_code_units = 32 * 1024;
static constexpr size_t maximum_pre_execution_script_text_source_bytes_per_document = 256 * 1024;
static constexpr size_t maximum_pre_execution_script_text_elements_per_document = 128;

DocumentCosmeticRuntime::DocumentCosmeticRuntime(DOM::Document& document)
    : m_document(document)
{
}

void DocumentCosmeticRuntime::visit_edges(Cell::Visitor& visitor)
{
    Base::visit_edges(visitor);
    visitor.visit(m_document);
    visitor.visit(m_procedural_world);
    visitor.visit(m_procedural_cleanup_function);
    visitor.visit(m_picker_world);
}

DocumentCosmeticRuntime& DocumentCosmeticRuntime::ensure(DOM::Document& document)
{
    if (auto runtime = document.content_blocker_runtime())
        return *runtime;
    auto runtime = document.heap().allocate<DocumentCosmeticRuntime>(document);
    document.set_content_blocker_runtime(runtime);
    return *runtime;
}

void DocumentCosmeticRuntime::detach()
{
    stop_procedural_filters();
    if (m_picker_world)
        m_picker_world->detach();
    m_picker_world = nullptr;
}

void DocumentCosmeticRuntime::stop_procedural_filters()
{
    if (m_procedural_cleanup_function) {
        if (auto* realm = m_procedural_cleanup_function->realm()) {
            HTML::TemporaryExecutionContext context(*realm, HTML::TemporaryExecutionContext::CallbacksEnabled::Yes);
            Vector<JS::Value, 0> arguments;
            (void)JS::call(realm->vm(), *m_procedural_cleanup_function, JS::js_undefined(), arguments.span());
        }
        m_procedural_cleanup_function = nullptr;
    }
    if (m_procedural_world)
        m_procedural_world->detach();
    m_procedural_world = nullptr;
}

static bool document_accepts_content_blocking(DOM::Document& document)
{
    if (document.is_decoded_svg() || document.is_initial_about_blank() || document.is_temporary_document_for_fragment_parsing())
        return false;
    if (document.has_been_destroyed() || !document.is_fully_active())
        return false;
    auto const& url = document.url();
    if (url.scheme() != "http"sv && url.scheme() != "https"sv)
        return false;
    return document.content_blocking_enabled();
}

// Evaluates a function expression in the isolated world and calls it there with the given arguments.
template<typename MakeArguments>
static ErrorOr<void> call_in_world(Customization::ScriptWorld& world, StringView function_source, MakeArguments make_arguments)
{
    auto source = Utf16String::from_utf8(function_source);
    auto completion = TRY(world.run(source.utf16_view()));
    if (completion.is_abrupt() || !completion.value().is_function())
        return Error::from_string_literal("Isolated world script did not evaluate to a function");
    auto& function = completion.value().as_function();
    auto* realm = function.realm();
    if (!realm)
        return Error::from_string_literal("Isolated world function has no realm");
    HTML::TemporaryExecutionContext context(*realm, HTML::TemporaryExecutionContext::CallbacksEnabled::Yes);
    auto arguments = make_arguments(*realm);
    auto result = JS::call(realm->vm(), function, JS::js_undefined(), arguments.span());
    if (result.is_error())
        return Error::from_string_literal("Isolated world function threw");
    return {};
}

template<typename MakeArguments>
static ErrorOr<GC::Ptr<JS::FunctionObject>> call_in_world_returning_function(Customization::ScriptWorld& world, StringView function_source, MakeArguments make_arguments)
{
    auto source = Utf16String::from_utf8(function_source);
    auto completion = TRY(world.run(source.utf16_view()));
    if (completion.is_abrupt() || !completion.value().is_function())
        return Error::from_string_literal("Isolated world script did not evaluate to a function");
    auto& function = completion.value().as_function();
    auto* realm = function.realm();
    if (!realm)
        return Error::from_string_literal("Isolated world function has no realm");
    HTML::TemporaryExecutionContext context(*realm, HTML::TemporaryExecutionContext::CallbacksEnabled::Yes);
    auto arguments = make_arguments(*realm);
    auto result = JS::call(realm->vm(), function, JS::js_undefined(), arguments.span());
    if (result.is_error())
        return Error::from_string_literal("Isolated world evaluator did not return a cleanup function");
    auto result_value = result.release_value();
    if (!result_value.is_function())
        return Error::from_string_literal("Isolated world evaluator did not return a cleanup function");
    return GC::Ptr<JS::FunctionObject> { &result_value.as_function() };
}

void DocumentCosmeticRuntime::start_for_document(DOM::Document& document)
{
    auto& blocker = ContentBlocker::the();
    if (!blocker.has_cosmetic_rules() || !document_accepts_content_blocking(document))
        return;

    auto& runtime = ensure(document);
    // document.open() replaces the parser; scriptlets and procedural filters still run once per document.
    if (runtime.m_started)
        return;
    runtime.m_started = true;

    auto resources = blocker.page_resources_for_url(document.url());

    runtime.m_pre_execution_script_text_incomplete = resources.pre_execution_script_text_filters_incomplete;
    if (!runtime.m_pre_execution_script_text_incomplete && !resources.pre_execution_script_text_filters_json.is_empty()) {
        auto parsed = JsonParser::parse(resources.pre_execution_script_text_filters_json);
        if (parsed.is_error() || !parsed.value().is_array()) {
            runtime.m_pre_execution_script_text_incomplete = true;
        } else {
            auto const& patterns = parsed.value().as_array();
            size_t total_pattern_bytes = 0;
            if (patterns.size() > maximum_pre_execution_script_text_filters) {
                runtime.m_pre_execution_script_text_incomplete = true;
            } else {
                for (auto const& value : patterns.values()) {
                    if (!value.is_string()) {
                        runtime.m_pre_execution_script_text_incomplete = true;
                        break;
                    }
                    auto const& pattern = value.as_string();
                    if (pattern.is_empty() || pattern.bytes().size() > maximum_pre_execution_script_text_filter_bytes_each
                        || pattern.contains('/') || pattern.contains('*')
                        || any_of(pattern.bytes(), [](u8 byte) { return is_ascii_control(byte); })) {
                        runtime.m_pre_execution_script_text_incomplete = true;
                        break;
                    }
                    if (pattern.bytes().size() > maximum_pre_execution_script_text_filter_bytes - total_pattern_bytes) {
                        runtime.m_pre_execution_script_text_incomplete = true;
                        break;
                    }
                    total_pattern_bytes += pattern.bytes().size();
                    runtime.m_pre_execution_script_text_includes.append(pattern);
                }
            }
        }
        if (runtime.m_pre_execution_script_text_incomplete)
            runtime.m_pre_execution_script_text_includes.clear();
    }

    // 1. Scriptlets run in the page's own realm, before any author script, because they must patch the globals that
    //    author scripts see. Their source comes only from the packaged resource pack; filter text supplies names and
    //    string arguments that adblock-rust serializes as JavaScript string literals.
    if (!resources.injected_script.is_empty() && document.is_scripting_enabled()) {
        StringBuilder builder;
        builder.append("(function () {\n"sv);
        builder.append(resources.injected_script);
        builder.append("\n})();\n"sv);
        auto source = Utf16String::from_utf8(builder.string_view());
        auto script = HTML::ClassicScript::create("ladybird-content-blocker-scriptlets.js"sv, move(source), document.relevant_settings_object(), document.base_url());
        (void)script->run();
    }

    // 2. Procedural filters run in an isolated world so that page scripts cannot observe or tamper with the evaluator.
    if (!resources.procedural_filters_json.is_empty() && document_accepts_content_blocking(document)
        && !document.page().content_blocking_protection_enabled(RequestProtection::DisableCosmetics, document.relevant_settings_object().top_level_creation_url)) {
        auto world = Customization::ScriptWorld::create(document);
        if (world.is_error()) {
            dbgln("Content blocker could not create an isolated world for procedural filters");
            return;
        }
        runtime.m_procedural_world = world.release_value();
        auto result = call_in_world_returning_function(*runtime.m_procedural_world, procedural_filter_evaluator_source, [&](JS::Realm& realm) {
            Vector<JS::Value, 1> arguments;
            arguments.append(JS::PrimitiveString::create(realm.vm(), Utf16String::from_utf8(resources.procedural_filters_json)));
            return arguments;
        });
        if (result.is_error()) {
            dbgln("Content blocker procedural filter evaluator did not start: {}", result.error());
            runtime.m_procedural_world->detach();
            runtime.m_procedural_world = nullptr;
        } else {
            runtime.m_procedural_cleanup_function = result.release_value();
        }
    }
}

void DocumentCosmeticRuntime::filter_inline_script_before_execution(HTML::HTMLScriptElement& script, Utf16View source)
{
    auto& document = script.document();
    auto runtime = document.content_blocker_runtime();
    if (!runtime || !runtime->m_started || runtime->m_pre_execution_script_text_includes.is_empty()
        || runtime->m_pre_execution_script_text_incomplete || !document_accepts_content_blocking(document)
        || !document.is_scripting_enabled())
        return;

    // External scripts have no inline node text to filter. Their response bytes and requests are
    // deliberately outside this document-text scriptlet subset.
    if (script.has_attribute_ns({}, HTML::AttributeNames::src))
        return;

    if (runtime->m_pre_execution_script_count_checked >= maximum_pre_execution_script_text_elements_per_document) {
        runtime->m_pre_execution_script_text_incomplete = true;
        runtime->m_pre_execution_script_text_includes.clear();
        dbgln("Content blocker pre-execution scriptlet reached its per-document element limit");
        return;
    }
    ++runtime->m_pre_execution_script_count_checked;

    if (source.length_in_code_units() > maximum_pre_execution_script_text_source_code_units) {
        runtime->m_pre_execution_script_text_incomplete = true;
        dbgln("Content blocker skipped an oversized inline script for bounded text matching");
        return;
    }
    auto source_utf8 = source.to_utf8();
    if (source_utf8.is_error())
        return;
    auto const& source_string = source_utf8.value();
    if (source_string.bytes().size() > maximum_pre_execution_script_text_source_bytes_per_document - runtime->m_pre_execution_script_text_bytes_checked) {
        runtime->m_pre_execution_script_text_incomplete = true;
        runtime->m_pre_execution_script_text_includes.clear();
        dbgln("Content blocker pre-execution scriptlet reached its per-document text limit");
        return;
    }
    runtime->m_pre_execution_script_text_bytes_checked += source_string.bytes().size();

    for (auto const& include : runtime->m_pre_execution_script_text_includes) {
        if (!source_string.contains(include))
            continue;
        // Keep the DOM and the Trusted-Types-checked execution cache in agreement. The source is
        // replaced before `prepare_script()` captures it for CSP and execution.
        script.string_replace_all(Utf16View {});
        script.set_string_text(Utf16View {});
        return;
    }
}

ErrorOr<String> DocumentCosmeticRuntime::filter_for_picked_selector(DOM::Document& document, StringView selector)
{
    selector = selector.trim_whitespace();
    if (selector.is_empty() || selector.length() > maximum_picked_selector_bytes)
        return Error::from_string_literal("Picked selector is empty or too long");
    for (auto byte : selector.bytes()) {
        if (byte < 0x20 || byte == 0x7f)
            return Error::from_string_literal("Picked selector contains control characters");
    }
    // A picked selector is plain CSS: no filter syntax, scriptlets, HTML filters or procedural operators.
    if (selector.contains("##"sv) || selector.contains("#@#"sv) || selector.contains("#?#"sv) || selector.contains("#$#"sv)
        || selector.starts_with("+js("sv) || selector.starts_with('^') || selector.contains('{') || selector.contains('}'))
        return Error::from_string_literal("Picked selector contains filter syntax");

    auto const& url = document.url();
    if ((url.scheme() != "http"sv && url.scheme() != "https"sv) || !url.host().has_value())
        return Error::from_string_literal("Elements can only be blocked on web pages");

    auto selector_utf16 = Utf16String::from_utf8(selector);
    if (document.query_selector_all(selector_utf16).is_exception())
        return Error::from_string_literal("Picked selector is not a valid CSS selector");

    auto host = url.serialized_host().to_byte_string();
    auto filter = TRY(String::formatted("{}##{}", host, selector));
    if (!ContentBlocker::is_valid_cosmetic_filter(filter))
        return Error::from_string_literal("Picked selector does not form a valid cosmetic filter");
    return filter;
}

ErrorOr<void> DocumentCosmeticRuntime::start_element_picker(DOM::Document& document, PickerMode mode, Optional<String> browser_ui_font_family, Optional<u8> browser_ui_font_size, GC::Ref<GC::Function<bool(PickerMode, String const&)>> on_picked)
{
    if (document.has_been_destroyed() || !document.is_fully_active() || !document.document_element())
        return Error::from_string_literal("The document cannot host the element picker");
    auto const& url = document.url();
    if (url.scheme() != "http"sv && url.scheme() != "https"sv)
        return Error::from_string_literal("Elements can only be blocked on web pages");

    auto& runtime = ensure(document);
    // Only one picker per document; starting again replaces the previous one.
    if (runtime.m_picker_world)
        runtime.m_picker_world->detach();
    runtime.m_picker_world = nullptr;

    auto world = Customization::ScriptWorld::create(document);
    if (world.is_error())
        return Error::from_string_literal("Could not create an isolated world for the element picker");
    runtime.m_picker_world = world.release_value();

    // The commit primitive works once and only while this picker's document is still the one it was started on.
    auto make_commit = [&](JS::Realm& realm) {
        auto behavior = GC::create_function<JS::ThrowCompletionOr<JS::Value>(JS::VM&)>(realm.heap(), GC::captures(GC::Weak<DOM::Document> { document }, on_picked, mode, false), [](GC::Weak<DOM::Document>& document, GC::Ref<GC::Function<bool(PickerMode, String const&)>>& on_picked, PickerMode& mode, bool& used, JS::VM& vm) -> JS::ThrowCompletionOr<JS::Value> {
            if (used || !document || document->has_been_destroyed() || !document->is_fully_active())
                return JS::Value(false);
            auto selector = TRY(vm.argument(0).to_utf16_string(vm)).to_utf8();
            // Reuse the cosmetic-filter validator for every mode: it checks the selector is
            // plain, bounded, valid CSS on an http(s) document.
            auto filter = filter_for_picked_selector(*document, selector);
            if (filter.is_error()) {
                dbgln("Element picker rejected a selector: {}", filter.error());
                return JS::Value(false);
            }
            used = true;
            // Pick stores the host-scoped cosmetic rule; Background/Invert store the bare selector.
            auto const& stored = (mode == PickerMode::Pick) ? filter.value() : selector;
            return JS::Value(on_picked->function()(mode, stored));
        });
        return JS::NativeFunction::create(realm, behavior, 1, "commit"_utf16_fly_string);
    };

    auto mode_string = "pick"_utf16;
    switch (mode) {
    case PickerMode::Pick:
        mode_string = "pick"_utf16;
        break;
    case PickerMode::Zap:
        mode_string = "zap"_utf16;
        break;
    case PickerMode::Background:
        mode_string = "background"_utf16;
        break;
    case PickerMode::Invert:
        mode_string = "invert"_utf16;
        break;
    }

    return call_in_world(*runtime.m_picker_world, element_picker_source, [&](JS::Realm& realm) {
        Vector<JS::Value, 4> arguments;
        arguments.append(JS::Value(make_commit(realm)));
        arguments.append(JS::PrimitiveString::create(realm.vm(), mode_string));
        arguments.append(browser_ui_font_family.has_value() ? JS::Value(JS::PrimitiveString::create(realm.vm(), Utf16String::from_utf8(browser_ui_font_family.value()))) : JS::js_null());
        arguments.append(browser_ui_font_size.has_value() ? JS::Value(static_cast<double>(browser_ui_font_size.value())) : JS::js_null());
        return arguments;
    });
}

}
