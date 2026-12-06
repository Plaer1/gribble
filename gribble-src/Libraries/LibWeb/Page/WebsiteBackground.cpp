/*
 * Copyright (c) 2026-present, the Ladybird developers.
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/CharacterTypes.h>
#include <AK/NeverDestroyed.h>
#include <AK/ScopeGuard.h>
#include <AK/StringBuilder.h>
#include <LibCore/Resource.h>
#include <LibJS/Runtime/AbstractOperations.h>
#include <LibJS/Runtime/ArrayBuffer.h>
#include <LibJS/Runtime/FunctionObject.h>
#include <LibJS/Runtime/NativeFunction.h>
#include <LibJS/Runtime/PrimitiveString.h>
#include <LibURL/Parser.h>
#include <LibWeb/Bindings/ImageBitmap.h>
#include <LibWeb/Customization/ScriptWorld.h>
#include <LibWeb/DOM/Document.h>
#include <LibWeb/HTML/ImageBitmap.h>
#include <LibWeb/HTML/Scripting/TemporaryExecutionContext.h>
#include <LibWeb/Page/WebsiteBackground.h>
#include <LibWeb/SVG/SVGDecodedImageData.h>
#include <LibWeb/WebIDL/Promise.h>
#include <LibWebCommon/Appearance/EmojiPack.h>

namespace Web {

GC_DEFINE_ALLOCATOR(WebsiteBackground);

static constexpr auto emoji_asset_root = "resource://ladybird/about-pages/newtab/emoji-assets/"sv;

static JS::Value load_emoji_image(JS::Realm& realm, DOM::Document& document, GC::Weak<Customization::ScriptWorld> world, StringView file)
{
    if (file.starts_with("pack/"sv) && file.ends_with(".webp"sv) && file.length() > 10) {
        auto seed = file.substring_view(5, file.length() - 10).to_number<u32>(TrimWhitespace::No);
        if (!seed.has_value())
            return JS::js_null();
        auto bytes = Appearance::bundled_emoji_pack_image(*seed);
        if (bytes.is_empty() || bytes.size() > 256 * KiB)
            return JS::js_null();
        auto copy = ByteBuffer::copy(bytes);
        if (copy.is_error())
            return JS::js_null();
        return JS::Value(JS::ArrayBuffer::create(realm, copy.release_value()));
    }
    if (!file.starts_with("twemoji/"sv) || !file.ends_with(".svg"sv) || file.length() <= 12 || file.length() > 96)
        return JS::js_null();
    for (auto character : file.substring_view(8, file.length() - 12)) {
        if (!is_ascii_hex_digit(character) && character != '-')
            return JS::js_null();
    }
    auto uri = MUST(String::formatted("{}{}", emoji_asset_root, file));
    auto url = URL::Parser::basic_parse(uri.bytes_as_string_view());
    auto resource = Core::Resource::load_from_uri(uri);
    if (!url.has_value() || resource.is_error() || !resource.value()->is_file()
        || resource.value()->data().is_empty() || resource.value()->data().size() > 256 * KiB)
        return JS::js_null();

    auto promise = WebIDL::create_promise(realm);
    SVG::SVGDecodedImageData::decode(document.page(), *url, resource.value()->data())
        ->when_resolved([root = GC::make_root(promise), world](auto& image) {
            if (!world || world->is_detached())
                return;
            auto& realm = WebIDL::promise_realm(*root);
            HTML::TemporaryExecutionContext context(realm, HTML::TemporaryExecutionContext::CallbacksEnabled::Yes);
            auto frame = image->default_frame({ 128, 128 });
            if (!frame.has_value()) {
                WebIDL::resolve_promise(*root, JS::js_null());
                return;
            }
            auto bitmap = HTML::ImageBitmap::create(move(frame));
            auto wrapper = Bindings::wrap(Bindings::host_defined_wrapper_world(realm), realm, bitmap);
            WebIDL::resolve_promise(*root, JS::Value { static_cast<JS::Object const*>(wrapper.ptr()) });
        })
        .when_rejected([root = GC::make_root(promise), world](Error&) {
            if (!world || world->is_detached())
                return;
            auto& realm = WebIDL::promise_realm(*root);
            HTML::TemporaryExecutionContext context(realm, HTML::TemporaryExecutionContext::CallbacksEnabled::Yes);
            WebIDL::resolve_promise(*root, JS::js_null());
        });
    return JS::Value(promise->promise());
}

static ErrorOr<Utf16String> load_renderer_source()
{
    StringBuilder source;
    source.append("(function () {\n'use strict';\n"sv);
    // These side-effect-free modules are shared with browser pages. Their dependencies are
    // included explicitly so neither the module loader nor website CSP needs special access.
    for (auto uri : {
             "resource://ladybird/about-pages/background-controls.js"sv,
             "resource://ladybird/about-pages/newtab/emoji-catalog.js"sv,
             "resource://ladybird/about-pages/newtab/effects.js"sv,
             "resource://ladybird/about-pages/website-background.js"sv,
         }) {
        auto resource = TRY(Core::Resource::load_from_uri(uri));
        if (!resource->is_file())
            return Error::from_string_literal("Missing bundled background script");
        for (auto line : StringView { resource->data() }.split_view('\n', SplitBehavior::KeepEmpty)) {
            line = line.trim("\r"sv, TrimMode::Right);
            if (line == "import { getBackgroundControls, normalizeBackgroundControls } from '../background-controls.js';"sv
                || line == "import { STANDARD_EMOJI_FILES, SYSTEM_EMOJI_GLYPHS } from './emoji-catalog.js';"sv)
                continue;
            if (line.starts_with("import "sv))
                return Error::from_string_literal("Unexpected import in the bundled background renderer");
            if (line.starts_with("export "sv))
                line = line.substring_view(7);
            source.append(line);
            source.append('\n');
        }
    }
    source.append("return createWebsiteBackground;\n})()"sv);
    return Utf16String::from_utf8(source.string_view());
}

ErrorOr<GC::Ref<WebsiteBackground>> WebsiteBackground::create(DOM::Document& document)
{
    static NeverDestroyed<ErrorOr<Utf16String>> source { load_renderer_source() };
    if (source->is_error())
        return Error::from_string_literal("Could not read the bundled background renderer");
    auto world_result = Customization::ScriptWorld::create(document);
    if (world_result.is_exception())
        return Error::from_string_literal("Could not create an isolated world for the website background");
    auto world = world_result.release_value();
    ArmedScopeGuard detach_on_failure = [&] { world->detach(); };
    auto completion = TRY(world->run(source->value().utf16_view()));
    if (completion.is_abrupt() || !completion.value().is_function())
        return Error::from_string_literal("Could not load the bundled website background");
    auto& factory = completion.value().as_function();
    auto* realm = factory.realm();
    if (!realm)
        return Error::from_string_literal("The website background has no realm");
    HTML::TemporaryExecutionContext context(*realm, HTML::TemporaryExecutionContext::CallbacksEnabled::Yes);

    auto load_emoji = GC::create_function<JS::ThrowCompletionOr<JS::Value>(JS::VM&)>(
        realm->heap(), GC::captures(GC::Weak<DOM::Document> { document }, GC::Weak<Customization::ScriptWorld> { *world }),
        [](GC::Weak<DOM::Document>& document, GC::Weak<Customization::ScriptWorld>& world, JS::VM& vm) -> JS::ThrowCompletionOr<JS::Value> {
            if (!document || !document->is_fully_active() || !world || world->is_detached() || !vm.argument(0).is_string())
                return JS::js_null();
            auto file = TRY(vm.argument(0).to_utf16_string(vm)).to_utf8();
            return load_emoji_image(*vm.current_realm(), *document, world, file);
        });
    auto load_emoji_asset = JS::NativeFunction::create(*realm, load_emoji, 1, "loadEmojiAsset"_utf16_fly_string);
    auto controller = JS::call(realm->vm(), factory, JS::js_undefined(), JS::Value(load_emoji_asset));
    if (controller.is_error() || !controller.value().is_function())
        return Error::from_string_literal("Could not start the website background");
    detach_on_failure.disarm();
    auto controller_value = controller.release_value();
    return GC::Heap::the().allocate<WebsiteBackground>(document, *world, controller_value.as_function());
}

WebsiteBackground::WebsiteBackground(DOM::Document& document, Customization::ScriptWorld& world, JS::FunctionObject& controller)
    : m_document(document)
    , m_world(world)
    , m_controller(controller)
{
}

void WebsiteBackground::visit_edges(Visitor& visitor)
{
    Base::visit_edges(visitor);
    visitor.visit(m_document);
    visitor.visit(m_world);
    visitor.visit(m_controller);
}

bool WebsiteBackground::call_controller(StringView action, String const& preferences, bool low_motion)
{
    if (m_world->is_detached())
        return false;
    auto& realm = *m_controller->realm();
    HTML::TemporaryExecutionContext context(realm, HTML::TemporaryExecutionContext::CallbacksEnabled::Yes);
    auto result = JS::call(realm.vm(), *m_controller, JS::js_undefined(),
        JS::Value(JS::PrimitiveString::create(realm.vm(), Utf16String::from_utf8(action))),
        JS::Value(JS::PrimitiveString::create(realm.vm(), Utf16String::from_utf8(preferences))), JS::Value(low_motion));
    return !result.is_error() && result.value().is_boolean() && result.value().as_bool();
}

bool WebsiteBackground::configure(String preferences, bool low_motion)
{
    if (preferences == m_preferences && low_motion == m_low_motion)
        return true;
    if (!call_controller("configure"sv, preferences, low_motion))
        return false;
    m_preferences = move(preferences);
    m_low_motion = low_motion;
    return true;
}

void WebsiteBackground::focus_changed()
{
    (void)call_controller("focus"sv);
}

void WebsiteBackground::detach()
{
    (void)call_controller("clear"sv);
    m_world->detach();
}

}
