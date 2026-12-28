/*
 * Copyright (c) 2018-2025, Andreas Kling <andreas@ladybird.org>
 * Copyright (c) 2022-2025, Aliaksandr Kalenik <kalenik.aliaksandr@gmail.com>
 * Copyright (c) 2025, Sam Atkins <sam@ladybird.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/QuickSort.h>
#include <AK/ScopeGuard.h>
#include <AK/StringBuilder.h>
#include <AK/UnicodeUtils.h>
#include <AK/Utf16StringBuilder.h>
#include <LibCore/EventLoop.h>
#include <LibCore/Timer.h>
#include <LibFetch/Loader/ContentBlocker.h>
#include <LibFetch/Loader/LoaderConfig.h>
#include <LibWeb/CSS/DevToolsStyleSheet.h>
#include <LibWeb/CSS/Enums.h>
#include <LibWeb/CSS/Parser/Parser.h>
#include <LibWeb/CSS/PropertyID.h>
#include <LibWeb/CSS/RustMediaList.h>
#include <LibWeb/CSS/StyleComputer.h>
#include <LibWeb/CSS/StyleEngineInput.h>
#include <LibWeb/CSS/StyleScope.h>
#include <LibWeb/CSS/StyleSheetImport.h>
#include <LibWeb/CSS/StyleSheetState.h>
#include <LibWeb/ComputedValuesRustFFI.h>
#include <LibWeb/DOM/Document.h>
#include <LibWeb/DOM/ShadowRoot.h>
#include <LibWeb/HTML/Scripting/Environments.h>
#include <LibWeb/Layout/NodeArena.h>
#include <LibWeb/Namespace.h>
#include <LibWeb/Page/Page.h>
#include <LibWeb/Platform/EventLoopPlugin.h>
#include <LibWeb/StyleEngineRustFFI.h>
#include <LibWeb/ValueParserRustFFI.h>

namespace Web::CSS {

static constexpr size_t maximum_customization_user_style_sheet_count = 256;
static constexpr size_t maximum_customization_user_style_sheet_id_bytes = 128;
static constexpr size_t maximum_customization_user_style_source_bytes = 2 * MiB;
static constexpr size_t maximum_customization_user_style_total_bytes = 16 * MiB;

static bool is_valid_customization_installation_id(StringView id)
{
    if (id.is_empty() || id.bytes().size() > maximum_customization_user_style_sheet_id_bytes)
        return false;
    for (auto byte : id.bytes()) {
        if (!is_ascii_alphanumeric(byte) && byte != '-' && byte != '_')
            return false;
    }
    return true;
}

static void call_with_sheet_state(void* context, void const* companion)
{
    (*static_cast<Function<void(StyleSheetState&)> const*>(context))(*static_cast<StyleSheetState*>(const_cast<void*>(companion)));
}

static void for_each_sheet(DOM::Node const& scope, StyleEngineFFI::FfiScopeSheets which, Function<void(StyleSheetState&)> const& callback)
{
    StyleEngineFFI::rust_style_scope_for_each_sheet(&scope, which, const_cast<Function<void(StyleSheetState&)>*>(&callback), call_with_sheet_state);
}

void StyleScope::for_each_css_style_sheet(Function<void(StyleSheetState&)> const& callback) const
{
    for_each_sheet(m_node, StyleEngineFFI::FfiScopeSheets::List, callback);
}

void StyleScope::for_each_css_and_adopted_style_sheet(Function<void(StyleSheetState&)> const& callback) const
{
    for_each_sheet(m_node, StyleEngineFFI::FfiScopeSheets::ListAndAdopted, callback);
}

u16& StyleScope::flags() const
{
    if (auto* shadow_root = as_if<DOM::ShadowRoot>(*m_node))
        return shadow_root_core(*shadow_root).style_scope_flags;
    return as<DOM::Document>(*m_node).m_document_core.style_scope_flags;
}

bool StyleScope::has_flag(u16 flag) const
{
    return flags() & flag;
}

void StyleScope::set_flag(u16 flag, bool value) const
{
    auto& flags = this->flags();
    flags = value ? (flags | flag) : (flags & ~flag);
}

// NB: The data, once made, lives as long as the node, so a reference to its fields stays good.
StyleEngineFFI::StyleScopeFields const* StyleScope::fields_if_any() const
{
    if (auto* shadow_root = as_if<DOM::ShadowRoot>(*m_node))
        return static_cast<StyleEngineFFI::StyleScopeFields const*>(shadow_root_core(*shadow_root).style_scope);
    return static_cast<StyleEngineFFI::StyleScopeFields const*>(as<DOM::Document>(*m_node).m_document_core.style_scope);
}

StyleEngineFFI::StyleScopeFields& StyleScope::fields() const
{
    auto const* fields = fields_if_any();
    if (!fields)
        fields = StyleEngineFFI::rust_style_scope_fields(m_node.ptr());
    return const_cast<StyleEngineFFI::StyleScopeFields&>(*fields);
}

void StyleScope::invalidate_style_cache() const
{
    StyleEngineFFI::rust_style_scope_invalidate_style_cache(m_node.ptr());
}

void StyleScope::invalidate_counter_style_cache() const
{
    StyleEngineFFI::rust_style_scope_invalidate_counter_style_cache(m_node.ptr());
}

bool StyleScope::list_style_type_depends_on_counter_value(StyleValueFFI::StyleValueData const* list_style_type) const
{
    Layout::ForcedReadScope read { document() };
    return StyleEngineFFI::rust_style_scope_list_style_type_depends_on_counter_value(m_node.ptr(), read, list_style_type);
}

void StyleScope::invalidate_user_style_sheet() const
{
    set_flag(StyleEngineFFI::STYLE_SCOPE_USER_STYLE_SHEET_NEEDS_UPDATE, true);
    if (auto* sheet = user_style_sheet()) {
        fields().user_style_sheet = nullptr;
        sheet->unref();
    }
    invalidate_style_cache();
    invalidate_counter_style_cache();
}

StyleSheetState* StyleScope::user_style_sheet() const
{
    auto const* fields = fields_if_any();
    return fields ? static_cast<StyleSheetState*>(const_cast<void*>(fields->user_style_sheet)) : nullptr;
}

u64 StyleScope::injected_user_style_sheets_version() const
{
    auto const* fields = fields_if_any();
    return fields ? fields->injected_user_style_sheets_version : 0;
}

u64 StyleScope::add_injected_style_sheet(Utf16String text, CascadeOrigin origin) const
{
    VERIFY(m_node->is_document());
    VERIFY(origin == CascadeOrigin::Author || origin == CascadeOrigin::User);
    static u64 s_next_handle = 1;

    auto sheet = parse_css_stylesheet(Parser::ParsingParams { document() }, text.utf16_view());
    auto handle = s_next_handle++;
    StyleEngineFFI::rust_style_scope_add_injected_sheet(m_node.ptr(), sheet->native_sheet().handle(), handle,
        origin == CascadeOrigin::User ? StyleEngineFFI::FfiInjectedOrigin::User : StyleEngineFFI::FfiInjectedOrigin::Author, move(text).into_raw());
    if (origin == CascadeOrigin::User)
        injected_user_style_sheets_did_change();
    return handle;
}

bool StyleScope::remove_injected_style_sheet(u64 handle) const
{
    auto origin = StyleEngineFFI::FfiInjectedOrigin::None;
    auto const* sheet = StyleEngineFFI::rust_style_scope_take_injected_sheet(m_node.ptr(), handle, &origin);
    if (!sheet)
        return false;
    if (origin == StyleEngineFFI::FfiInjectedOrigin::User)
        injected_user_style_sheets_did_change();
    static_cast<StyleSheetState*>(const_cast<void*>(sheet))->unref();
    return true;
}

bool StyleScope::remove_injected_style_sheets(Utf16View text, CascadeOrigin origin) const
{
    Vector<u64> handles;
    StyleEngineFFI::rust_style_scope_for_each_injected_sheet_handle(m_node.ptr(), Utf16String::from_utf16(text).into_raw(),
        origin == CascadeOrigin::User ? StyleEngineFFI::FfiInjectedOrigin::User : StyleEngineFFI::FfiInjectedOrigin::Author,
        &handles, [](void* handles, u64 handle) { static_cast<Vector<u64>*>(handles)->append(handle); });
    for (auto handle : handles)
        remove_injected_style_sheet(handle);
    return !handles.is_empty();
}

void StyleScope::injected_user_style_sheets_did_change() const
{
    // NB: As with a new user style sheet, the style engine takes the change in when the document's user-agent and user
    //     sheets are recorded, which happens now if the document has a style computer yet.
    ++fields().injected_user_style_sheets_version;
    invalidate_style_cache();
    invalidate_counter_style_cache();
    if (document().style_computer_if_created())
        record_non_author_stylesheets(document());
}

// Parsing a rule list is inert. Creating a StyleSheetState can start import fetches,
// so a batch must pass preflight in full before any member becomes a live sheet.
struct PreparedUserOriginSheet {
    RustRuleList rules;
    GC::Ptr<DOM::Document> parsing_document;

    NonnullRefPtr<StyleSheetState> create_sheet() &&
    {
        return StyleSheetState::create(move(rules), parsing_document, {}, {});
    }
};

static ErrorOr<PreparedUserOriginSheet> prepare_user_origin_sheet(DOM::Document& document, Utf16View source)
{
    if (source.is_empty())
        return PreparedUserOriginSheet { {}, nullptr };
    auto rules = Parser::Parser { Parser::ParsingParams { document } }.parse_as_stylesheet_contents(source);
    bool has_import = false;
    rules.for_each_rule([&](RustRuleView const& rule) {
        has_import = rule.type() == RustRule::Type::Import;
        return !has_import;
    });
    if (has_import)
        return Error::from_string_literal("User-origin stylesheets with @import are unsupported");
    return PreparedUserOriginSheet { move(rules), &document };
}

extern "C" bool web_css_devtools_has_rule(Parser::ValueParserFFI::NativeStyleSheet const*, u64);
extern "C" bool web_css_devtools_replace(Parser::ValueParserFFI::NativeStyleSheet const*, Parser::ValueParserFFI::NativeStyleSheet const*, FlatPtr);

// Address sheets by the active document's owner node, not by URL. Multiple
// link elements can load the same resource and still have distinct CSSOMs.
JsonObject devtools_edit_style_sheet(DOM::Document& document, JsonObject const& edit)
{
    JsonObject result;
    result.set("requestId"sv, edit.get_u64("requestId"sv).value_or(0));
    auto fail = [&](StringView message) {
        result.set("error"sv, message);
        return move(result);
    };
    auto owner = edit.get_i64("domElementUniqueId"sv);
    if (!owner.has_value())
        return fail("This sheet has no editable owner."sv);
    RefPtr<StyleSheetState> sheet;
    document.style_scope().for_each_css_style_sheet([&](StyleSheetState& candidate) {
        if (auto* node = candidate.owner_node(); node && node->unique_id().value() == *owner)
            sheet = &candidate;
    });
    if (!sheet || sheet->is_injected() || sheet->constructed() || !sheet->is_origin_clean() || sheet->native_sheet().flag(RustStyleSheet::Flag::DisallowModification))
        return fail("No editable author sheet for this document."sv);
    auto original = sheet->source_text();
    if (!original.has_value() || !sheet->import_rules().is_empty())
        return fail("Generated sheets and sheets with imports are read-only."sv);
    auto token = MUST(String::formatted("{}:{}", document.unique_id().value(), sheet->native_sheet().identity()));
    auto expected = edit.get_string("expected"sv);
    auto replacement = edit.get_string("source"sv);
    auto disabled = edit.get_bool("disabled"sv);
    if (auto rule = edit.get_string("ruleToken"sv); rule.has_value()) {
        auto identity = rule->to_number<u64>();
        if (!identity.has_value() || !web_css_devtools_has_rule(sheet->native_sheet().handle(), *identity))
            return fail("The selected rule has changed. Refresh and try again."sv);
    }
    if (replacement.has_value() || disabled.has_value()) {
        auto previous_token = edit.get_string("token"sv);
        if (!previous_token.has_value() || token != *previous_token || !expected.has_value() || *expected != original->to_utf8()
            || edit.get_bool("wasDisabled"sv) != sheet->disabled())
            return fail("Sheet changed. Refresh before editing."sv);
        if (replacement.has_value()) {
            // CSSOM changes need not update the cached authored text. Compare
            // parsed rules too before replacing them, so page edits survive.
            auto original_rules = prepare_user_origin_sheet(document, original->utf16_view());
            if (original_rules.is_error())
                return fail("Sheets with imports are read-only."sv);
            auto baseline = original_rules.release_value().create_sheet();
            auto text = Utf16String::from_utf8(*replacement);
            bool clean = false;
            auto parsed = Parser::Parser { Parser::ParsingParams(document) }.parse_as_stylesheet_contents(text, &clean);
            bool has_import = false;
            parsed.for_each_rule([&](RustRuleView const& rule) {
                has_import = rule.type() == RustRule::Type::Import;
                return !has_import;
            });
            if (has_import)
                return fail("Cannot apply an @import using the live editor."sv);
            if (!clean)
                return fail("The CSS parser rejected a rule or declaration. Check the draft."sv);
            if (!web_css_devtools_replace(sheet->native_sheet().handle(), baseline->native_sheet().handle(), move(text).into_raw()))
                return fail("The page changed its CSS rules. Reload before editing."sv);
        }
        if (disabled.has_value())
            sheet->set_disabled(*disabled);
    }
    result.set("token"sv, move(token));
    result.set("disabled"sv, sheet->disabled());
    result.set("source"sv, sheet->source_text().value_or(Utf16String {}).to_utf8());
    return result;
}

static size_t user_style_source_bytes(Utf16View source, size_t limit)
{
    // Every UTF-16 code unit costs at least one UTF-8 byte. Most styles are already ASCII.
    auto units = source.length_in_code_units();
    if (source.has_ascii_storage() || units > limit)
        return units;
    size_t bytes = 0;
    for (auto code_point : source) {
        bytes += AK::UnicodeUtils::bytes_to_store_code_point_in_utf8(code_point);
        if (bytes > limit)
            break;
    }
    return bytes;
}

ErrorOr<void> StyleScope::replace_customization_user_style_sheets(ReadonlySpan<CustomizationUserStyleSheetInput> inputs)
{
    if (!m_node->is_document())
        return Error::from_string_literal("Customization user styles can only be installed in a document scope");
    if (inputs.size() > maximum_customization_user_style_sheet_count)
        return Error::from_string_literal("Customization user style count exceeds limit");

    size_t aggregate_source_bytes = 0;
    HashTable<String> installation_ids;
    Vector<PreparedUserOriginSheet> prepared;
    prepared.ensure_capacity(inputs.size());
    for (auto const& input : inputs) {
        auto id = input.installation_id.bytes_as_string_view();
        if (!is_valid_customization_installation_id(id))
            return Error::from_string_literal("Customization user style installation ID is invalid");
        if (input.revision == 0)
            return Error::from_string_literal("Customization user style revision must be nonzero");
        if (installation_ids.set(input.installation_id) != AK::HashSetResult::InsertedNewEntry)
            return Error::from_string_literal("Customization user style installation IDs must be unique");

        auto source_bytes = user_style_source_bytes(input.css_text.utf16_view(), maximum_customization_user_style_source_bytes);
        if (source_bytes > maximum_customization_user_style_source_bytes)
            return Error::from_string_literal("Customization user style source exceeds 2 MiB");
        if (source_bytes > maximum_customization_user_style_total_bytes - min(aggregate_source_bytes, maximum_customization_user_style_total_bytes))
            return Error::from_string_literal("Aggregate customization user style source exceeds 16 MiB");
        aggregate_source_bytes += source_bytes;

        prepared.append(TRY(prepare_user_origin_sheet(document(), input.css_text.utf16_view())));
    }

    Vector<DOM::Document::CustomizationUserStyleSheet> replacement;
    replacement.ensure_capacity(inputs.size());
    for (size_t i = 0; i < inputs.size(); ++i) {
        auto const& input = inputs[i];
        replacement.append(DOM::Document::CustomizationUserStyleSheet {
            .installation_id = input.installation_id,
            .revision = input.revision,
            .order = input.order,
            .sheet = move(prepared[i]).create_sheet(),
        });
    }

    AK::quick_sort(replacement, [](auto const& left, auto const& right) {
        if (left.order != right.order)
            return left.order < right.order;
        return left.installation_id < right.installation_id;
    });

    document().m_customization_user_style_sheets = move(replacement);
    injected_user_style_sheets_did_change();
    return {};
}

bool StyleScope::remove_customization_user_style_sheet(StringView installation_id, u32 expected_revision)
{
    if (!m_node->is_document())
        return false;
    Optional<size_t> index;
    for (size_t i = 0; i < document().m_customization_user_style_sheets.size(); ++i) {
        auto const& sheet = document().m_customization_user_style_sheets[i];
        if (sheet.installation_id == installation_id && sheet.revision == expected_revision) {
            index = i;
            break;
        }
    }
    if (!index.has_value())
        return false;

    document().m_customization_user_style_sheets.remove(*index);
    injected_user_style_sheets_did_change();
    return true;
}

ErrorOr<void> StyleScope::set_native_appearance_user_style_sheet(Utf16View css_text)
{
    if (!m_node->is_document())
        return Error::from_string_literal("Native appearance styles can only be installed in a document scope");

    constexpr size_t maximum_native_appearance_style_bytes = 256 * KiB;
    if (css_text.is_empty()) {
        document().m_native_appearance_user_style_sheet = nullptr;
    } else {
        if (user_style_source_bytes(css_text, maximum_native_appearance_style_bytes) > maximum_native_appearance_style_bytes)
            return Error::from_string_literal("Native appearance stylesheet exceeds 256 KiB");
        auto prepared = TRY(prepare_user_origin_sheet(document(), css_text));
        document().m_native_appearance_user_style_sheet = move(prepared).create_sheet();
    }

    injected_user_style_sheets_did_change();
    return {};
}

void StyleScope::build_user_style_sheet_if_needed() const
{
    if (!has_flag(StyleEngineFFI::STYLE_SCOPE_USER_STYLE_SHEET_NEEDS_UPDATE) || !is<DOM::Document>(*m_node))
        return;

    set_flag(StyleEngineFFI::STYLE_SCOPE_USER_STYLE_SHEET_NEEDS_UPDATE, false);
    auto user_style_source = document().page().user_style();
    auto const& content_blocker_style_source = document().content_blocker_style_sheet();

    Utf16StringBuilder source;
    if (user_style_source.has_value())
        source.append(user_style_source->utf16_view());
    if (!content_blocker_style_source.is_empty()) {
        if (!source.is_empty())
            source.append_ascii('\n');
        source.append(content_blocker_style_source.utf16_view());
    }

    Parser::ParsingParams params(document());
    if (!document().is_decoded_svg()) {
        auto const& origin = document().origin();
        auto top_level_origin = document().relevant_settings_object().top_level_origin().value_or(origin);
        auto selectors = current_loader_config()->config.site_compatibility->data.selectors_to_hide(top_level_origin, origin);
        for (auto const& selector : selectors) {
            auto text = Utf16String::from_utf8(selector);
            size_t serialized = 0;
            if (!StyleEngineFFI::rust_css_serialize_selector_text(text.raw_identity(), &serialized))
                continue;
            source.append_ascii('\n');
            auto serialized_selector = Utf16String::adopt_raw(serialized);
            source.append(serialized_selector.utf16_view());
            source.append_ascii(" { display: none !important; }"sv);
        }
    }
    if (!source.is_empty()) {
        auto* previous = user_style_sheet();
        fields().user_style_sheet = &parse_css_stylesheet(params, source.view()).leak_ref();
        if (previous)
            previous->unref();
    }
}

extern "C" void rust_register_preparsed_user_agent_stylesheets();

namespace {

// Registers the compile-time parsed UA style sheets and their static atom table before main() so
// ProcessAtoms pre-interns them at their fixed IDs before any document or style engine is created.
struct RegisterPreparsedUserAgentStyleSheets {
    RegisterPreparsedUserAgentStyleSheets()
    {
        rust_register_preparsed_user_agent_stylesheets();
    }
};
RegisterPreparsedUserAgentStyleSheets s_register_preparsed_user_agent_stylesheets;

}

using Parser::ValueParserFFI::UserAgentStyleSheetKind;

// The user agent style sheets are parsed as LibWeb is built. A sheet here is the rule list over those tables, which
// the process makes when it first needs the sheet.
static StyleSheetState& user_agent_stylesheet(UserAgentStyleSheetKind kind)
{
    static auto& sheets = *new Array<RefPtr<StyleSheetState>, 4>;
    auto& sheet = sheets[to_underlying(kind)];
    if (!sheet)
        sheet = StyleSheetState::create(RustRuleList { Parser::ValueParserFFI::rust_preparsed_user_agent_stylesheet(kind) }, nullptr, {}, {});
    return *sheet;
}

static bool s_user_agent_rules_were_prepared_before_any_document = false;

static void prepare_user_agent_rules(MediaEnvironmentSnapshot const& environment, Parser::ValueParserFFI::UserAgentIndexThread index_on)
{
    auto& sheet = user_agent_stylesheet(UserAgentStyleSheetKind::Default);
    Parser::ValueParserFFI::rust_user_agent_style_sheet_prepare(sheet.native_sheet().handle(), environment.ffi_environment(nullptr), index_on);
}

void StyleScope::prepare_user_agent_rules(DOM::Document& document)
{
    // NB: A document outside an event loop has no task to do this in, and is only there to be looked at by a test.
    static bool prepared = false;
    if (prepared || !Core::EventLoop::is_running())
        return;
    prepared = true;
    if (!s_user_agent_rules_were_prepared_before_any_document) {
        Platform::EventLoopPlugin::the().deferred_invoke(GC::create_function(document.heap(), GC::captures(GC::Ref { document }), [](auto& document) {
            CSS::prepare_user_agent_rules(MediaEnvironmentSnapshot { document }, Parser::ValueParserFFI::UserAgentIndexThread::OfItsOwn);
        }));
    }

    // What only the process keeps goes some time after its last use, however idle the process is by then.
    static auto& prune_timer = *new RefPtr<Core::Timer>;
    prune_timer = Core::Timer::create_repeating(AK::Duration::from_seconds(60), [] { Parser::ValueParserFFI::rust_style_prune_kept_data(); });
    prune_timer->start();
}

void StyleScope::prepare_user_agent_rules_before_any_document()
{
    VERIFY(!s_user_agent_rules_were_prepared_before_any_document);
    s_user_agent_rules_were_prepared_before_any_document = true;
    CSS::prepare_user_agent_rules(MediaEnvironmentSnapshot::of_a_page_with_scripting(), Parser::ValueParserFFI::UserAgentIndexThread::Calling);
}

void StyleScope::release_kept_data()
{
    Parser::ValueParserFFI::rust_style_release_kept_data();
}

void StyleScope::release_shaped_texts()
{
    Parser::ValueParserFFI::rust_style_release_shaped_texts();
}

void StyleScope::for_each_user_agent_stylesheet(bool include_quirks_mode_stylesheet, NamespaceStyleSheets namespace_style_sheets, Function<void(CSS::StyleSheetState&, StyleSheetIdentifier const&)> const& callback)
{
    auto callback_with_identifier = [&](StyleSheetState& sheet, Utf16String url) {
        StyleSheetIdentifier identifier {
            .type = StyleSheetIdentifier::Type::UserAgent,
            .url = move(url),
        };
        callback(sheet, identifier);
    };

    callback_with_identifier(user_agent_stylesheet(UserAgentStyleSheetKind::Default), "CSS/Default.css"_utf16);
    if (include_quirks_mode_stylesheet)
        callback_with_identifier(user_agent_stylesheet(UserAgentStyleSheetKind::QuirksMode), "CSS/QuirksMode.css"_utf16);
    // Each sheet declares a default namespace, so even its universal selector only matches
    // elements in that namespace.
    if (CSS::has_flag(namespace_style_sheets, NamespaceStyleSheets::MathML))
        callback_with_identifier(user_agent_stylesheet(UserAgentStyleSheetKind::MathML), "MathML/Default.css"_utf16);
    if (CSS::has_flag(namespace_style_sheets, NamespaceStyleSheets::SVG))
        callback_with_identifier(user_agent_stylesheet(UserAgentStyleSheetKind::SVG), "SVG/Default.css"_utf16);
}

void StyleScope::for_each_stylesheet(CascadeOrigin cascade_origin, Function<void(CSS::StyleSheetState&)> const& callback) const
{
    if (cascade_origin == CascadeOrigin::UserAgent) {
        for_each_user_agent_stylesheet(document().in_quirks_mode(), document().namespace_style_sheets(), [&](auto& sheet, auto const&) {
            callback(sheet);
        });
    }
    if (cascade_origin == CascadeOrigin::User) {
        build_user_style_sheet_if_needed();
        if (auto* sheet = user_style_sheet())
            callback(*sheet);
        for_each_sheet(m_node, StyleEngineFFI::FfiScopeSheets::InjectedUser, callback);
        if (m_node->is_document()) {
            for (auto const& entry : document().m_customization_user_style_sheets)
                callback(*entry.sheet);
            if (document().m_native_appearance_user_style_sheet)
                callback(*document().m_native_appearance_user_style_sheet);
        }
    }
    if (cascade_origin == CascadeOrigin::Author) {
        for_each_active_css_style_sheet(move(callback));
    }
}

TreeScopeID StyleScope::style_engine_tree_scope() const
{
    return style_engine_tree_scope_for(*m_node);
}

DOM::Document& StyleScope::document() const
{
    return m_node->document();
}

void StyleScope::for_each_active_css_style_sheet(Function<void(CSS::StyleSheetState&)> const& callback) const
{
    for_each_sheet(m_node, StyleEngineFFI::FfiScopeSheets::Active, callback);
}

void StyleEngineFFI::web_css_document_non_author_sheets(DOM::Node const* document, FfiNonAuthorSheets which, void* context, void (*callback)(void*, Parser::ValueParserFFI::NativeStyleSheet const*))
{
    auto style_scope = as<DOM::Document>(*document).style_scope();
    if (which == FfiNonAuthorSheets::BuildUserStyleSheet) {
        style_scope.build_user_style_sheet_if_needed();
        return;
    }
    style_scope.for_each_stylesheet(which == FfiNonAuthorSheets::UserAgent ? CascadeOrigin::UserAgent : CascadeOrigin::User, [&](StyleSheetState& sheet) {
        callback(context, sheet.native_sheet().handle());
    });
}

void const* StyleEngineFFI::web_css_layout_node_arena_host(DOM::Node const* document_node, bool create)
{
    auto& document = const_cast<DOM::Document&>(as<DOM::Document>(*document_node));
    if (create)
        return document.layout_node_arena().host();
    auto* arena = document.layout_node_arena_if_created();
    return arena ? arena->host() : nullptr;
}

}
