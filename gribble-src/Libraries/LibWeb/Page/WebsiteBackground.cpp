/*
 * Copyright (c) 2026-present, the Ladybird developers.
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/CharacterTypes.h>
#include <AK/NeverDestroyed.h>
#include <AK/JsonValue.h>
#include <AK/ScopeGuard.h>
#include <AK/StringBuilder.h>
#include <LibCore/Resource.h>
#include <LibURL/Parser.h>
#include <LibWeb/Customization/ScriptWorld.h>
#include <LibWeb/DOM/Document.h>
#include <LibWeb/HTML/ImageBitmap.h>
#include <LibWeb/HTML/DecodedImageData.h>
#include <LibWeb/HTML/Scripting/ClassicScript.h>
#include <LibWeb/HTML/Scripting/TemporaryExecutionContext.h>
#include <LibWeb/Page/WebsiteBackground.h>
#include <LibWeb/SVG/SVGDecodedImageData.h>
#include <LibWeb/WebIDL/Promise.h>
#include <LibWebCommon/Appearance/EmojiPack.h>

namespace Web {

GC_DEFINE_ALLOCATOR(WebsiteBackground);

static constexpr auto emoji_asset_root = "resource://ladybird/about-pages/newtab/emoji-assets/"sv;

extern "C" bool web_run_page_customization_bootstrap(HTML::ClassicScript&, GC::Cell&, bool is_picker);
extern "C" void web_resolve_background_emoji_bytes(WebIDL::Promise&, u8 const*, size_t);

extern "C" void web_load_background_emoji(GC::Function<void(Utf16String, WebIDL::Promise&)>& callback, FlatPtr file, WebIDL::Promise& promise);

extern "C" void web_load_background_emoji(GC::Function<void(Utf16String, WebIDL::Promise&)>& callback, FlatPtr file, WebIDL::Promise& promise)
{
    callback.function()(Utf16String::adopt_raw(file), promise);
}

static void load_emoji_image(DOM::Document& document, GC::Weak<Customization::ScriptWorld> world, StringView file, WebIDL::Promise& promise)
{
    if (file.starts_with("pack/"sv) && file.ends_with(".webp"sv) && file.length() > 10) {
        auto seed = file.substring_view(5, file.length() - 10).to_number<u32>(TrimWhitespace::No);
        if (seed.has_value()) {
            auto bytes = Appearance::bundled_emoji_pack_image(*seed);
            if (!bytes.is_empty() && bytes.size() <= 256 * KiB) {
                web_resolve_background_emoji_bytes(promise, bytes.data(), bytes.size());
                return;
            }
        }
        return web_resolve_background_emoji_bytes(promise, nullptr, 0);
    }
    if (!file.starts_with("twemoji/"sv) || !file.ends_with(".svg"sv) || file.length() <= 12 || file.length() > 96)
        return web_resolve_background_emoji_bytes(promise, nullptr, 0);
    for (auto character : file.substring_view(8, file.length() - 12)) {
        if (!is_ascii_hex_digit(character) && character != '-')
            return web_resolve_background_emoji_bytes(promise, nullptr, 0);
    }
    auto uri = MUST(String::formatted("{}{}", emoji_asset_root, file));
    auto url = URL::Parser::basic_parse(uri.bytes_as_string_view());
    auto resource = Core::Resource::load_from_uri(uri);
    if (!url.has_value() || resource.is_error() || !resource.value()->is_file()
        || resource.value()->data().is_empty() || resource.value()->data().size() > 256 * KiB)
        return web_resolve_background_emoji_bytes(promise, nullptr, 0);

    SVG::decode_svg_image(document.page(), *url, resource.value()->data())
        ->when_resolved([root = GC::Root { promise }, world, scheme = document.page().preferred_color_scheme()](auto& image) {
            if (!world || world->is_detached())
                return;
            HTML::TemporaryExecutionContext context(WebIDL::promise_relevant_settings_object(*root), HTML::TemporaryExecutionContext::CallbacksEnabled::Yes);
            auto frame = image->default_frame({ 128, 128 }, scheme);
            if (!frame.has_value())
                return web_resolve_background_emoji_bytes(*root, nullptr, 0);
            WebIDL::resolve_promise(*root, HTML::ImageBitmap::create(move(frame)));
        })
        .when_rejected([root = GC::Root { promise }, world](Error&) {
            if (!world || world->is_detached())
                return;
            HTML::TemporaryExecutionContext context(WebIDL::promise_relevant_settings_object(*root), HTML::TemporaryExecutionContext::CallbacksEnabled::Yes);
            web_resolve_background_emoji_bytes(*root, nullptr, 0);
        });
}

static ErrorOr<Utf16String> load_renderer_source()
{
    StringBuilder source;
    source.append("let gribbleWebsiteController; (loadEmojiAsset) => {\n'use strict';\n"sv);
    // These side-effect-free modules are shared with browser pages. Their dependencies are
    // included explicitly so neither the module loader nor website CSP needs special access.
    struct Module {
        StringView file;
        StringView exports;
        StringView import_path;
    };
    static constexpr Module modules[] = {
        { "background-controls.js"sv, "getBackgroundControls, normalizeBackgroundControls"sv, "../background-controls.js"sv },
        { "newtab/emoji-catalog.js"sv, "STANDARD_EMOJI_FILES"sv, "./emoji-catalog.js"sv },
        { "newtab/graphics/background-scale.js"sv, "backgroundBackingScale"sv, "./graphics/background-scale.js"sv },
        { "newtab/graphics/kene-pulse.js"sv, "pulseGain"sv, "./graphics/kene-pulse.js"sv },
        { "newtab/graphics/kene-tail-batch.js"sv, "createKeneTailBatch, traceKeneRange"sv, "./graphics/kene-tail-batch.js"sv },
        { "newtab/graphics/lcars-status-sweep.js"sv, "createLcarsStatusSweep"sv, "./graphics/lcars-status-sweep.js"sv },
        { "newtab/graphics/drift-sprites.js"sv, "nativeDriftSprite, nativeEmojiSprite, rasterGem"sv, "./graphics/drift-sprites.js"sv },
        { "newtab/graphics/matrix-glyphs.js"sv, "createMatrixGlyphCache"sv, "./graphics/matrix-glyphs.js"sv },
        { "newtab/graphics/starfield.js"sv, "createStarfieldRenderer"sv, "./graphics/starfield.js"sv },
        { "newtab/graphics/theme-defaults.js"sv, "themeAppearanceDefaults"sv, "./graphics/theme-defaults.js"sv },
        { "newtab/effects.js"sv, "OPEN_CLANK_EFFECT_PATTERNS, createDashboardEffect"sv, {} },
        { "website-background.js"sv, "createWebsiteBackground"sv, {} },
    };
    Vector<String> available_imports;
    for (auto const& module : modules) {
        auto uri = TRY(String::formatted("resource://ladybird/about-pages/{}", module.file));
        auto resource = TRY(Core::Resource::load_from_uri(uri));
        if (!resource->is_file())
            return Error::from_string_literal("Missing bundled background script");
        source.appendff("const {{ {} }} = (() => {{\n", module.exports);
        for (auto line : StringView { resource->data() }.split_view('\n', SplitBehavior::KeepEmpty)) {
            line = line.trim("\r"sv, TrimMode::Right);
            if (line.starts_with("import "sv)) {
                // Starfield imports just one of the already bound sibling sprite helpers.
                if (module.file == "newtab/graphics/starfield.js"sv && line == "import { nativeEmojiSprite } from './drift-sprites.js';"sv)
                    continue;
                if (!available_imports.contains_slow(line))
                    return Error::from_string_literal("Unexpected import in the bundled background renderer");
                continue;
            }
            if (line.starts_with("export "sv))
                line = line.substring_view(7);
            source.append(line);
            source.append('\n');
        }
        source.appendff("return {{ {} }};\n}})();\n", module.exports);
        if (!module.import_path.is_empty())
            available_imports.append(TRY(String::formatted("import {{ {} }} from '{}';", module.exports, module.import_path)));
    }
    source.appendff("gribbleWebsiteController = createWebsiteBackground(loadEmojiAsset, {});\n}}"sv, Appearance::bundled_emoji_pack_count());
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
    auto script = TRY(world->create_script(source->value().utf16_view()));
    auto load_emoji = GC::create_function<void(Utf16String, WebIDL::Promise&)>(
        document.heap(), GC::captures(GC::Weak<DOM::Document> { document }, GC::Weak<Customization::ScriptWorld> { *world }),
        [](auto& document, auto& world, Utf16String file, WebIDL::Promise& promise) {
            if (!document || !document->is_fully_active() || !world || world->is_detached())
                return web_resolve_background_emoji_bytes(promise, nullptr, 0);
            load_emoji_image(*document, world, file.to_utf8(), promise);
        });
    HTML::TemporaryExecutionContext execution_context { document.relevant_settings_object(), HTML::TemporaryExecutionContext::CallbacksEnabled::Yes };
    if (!web_run_page_customization_bootstrap(script, load_emoji, false))
        return Error::from_string_literal("Could not start the website background");
    detach_on_failure.disarm();
    return GC::Heap::the().allocate<WebsiteBackground>(document, *world);
}

WebsiteBackground::WebsiteBackground(DOM::Document& document, Customization::ScriptWorld& world)
    : m_document(document)
    , m_world(world)
{
}

void WebsiteBackground::visit_edges(Visitor& visitor)
{
    Base::visit_edges(visitor);
    visitor.visit(m_document);
    visitor.visit(m_world);
}

bool WebsiteBackground::call_controller(StringView action, String const& preferences, bool low_motion)
{
    if (m_world->is_detached())
        return false;
    auto source = String::formatted("String(gribbleWebsiteController({}, {}, {}))", JsonValue(action).serialized(), JsonValue(preferences).serialized(), low_motion ? "true"sv : "false"sv);
    if (source.is_error())
        return false;
    auto script_source = Utf16String::from_utf8(source.value());
    auto result = m_world->run_for_string_result(script_source.utf16_view());
    return !result.is_error() && result.value().has_value() && result.value()->utf16_view() == u"true"sv;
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
