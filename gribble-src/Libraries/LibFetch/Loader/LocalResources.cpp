/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/JsonObject.h>
#include <AK/StringBuilder.h>
#include <LibCore/Resource.h>
#include <LibFetch/Loader/GeneratedPagesLoader.h>
#include <LibFetch/Loader/LocalResources.h>
#include <LibURL/InternalURLs.h>
#include <LibURL/URL.h>
#include <LibWebCommon/Appearance/EmojiPack.h>
#include <LibWebCommon/Loader/FileResponseHeaders.h>

#include <stdlib.h>

namespace Web {

StringView ui_locale()
{
    auto* language = getenv("GRIBBLE_UI_LOCALE");
    if (language && (StringView { language, strlen(language) }) == "zh-CN"sv)
        return "zh-CN"sv;
    if (language && (StringView { language, strlen(language) }) == "hi"sv)
        return "hi"sv;
    return "en"sv;
}

static ByteString catalog_json()
{
    auto language = ui_locale();
    if (language == "en"sv)
        return {};
    auto resource = Core::Resource::load_from_uri(ByteString::formatted("resource://ladybird/locales/{}.json", language));
    if (resource.is_error())
        return {};
    return StringView(resource.value()->data());
}

ByteString localized_ui_string(StringView key)
{
#if defined(AK_OS_MACOS) && defined(__clang__)
#    pragma clang diagnostic push
#    pragma clang diagnostic warning "-Wexit-time-destructors"
#endif
    static auto const messages = [] {
        auto json = catalog_json();
        if (!json.is_empty()) {
            auto parsed = JsonValue::from_string(json);
            if (!parsed.is_error() && parsed.value().is_object())
                return move(parsed.value().as_object());
        }
        return JsonObject {};
    }();
    if (auto value = messages.get_string(key); value.has_value() && !value->is_empty())
        return value->to_byte_string();
    return key;
}

// Raw-text script elements terminate at a literal closing tag even for JSON.
static ByteString const& ui_messages()
{
    static auto const script = []() -> ByteString {
        auto json = catalog_json();
        if (json.is_empty())
            return {};
        return ByteString::formatted(R"(<script type="application/json" id="gribble-ui-messages" lang="{}">{}</script>)", ui_locale(), json.replace("<"sv, "\\u003c"sv));
    }();
#if defined(AK_OS_MACOS) && defined(__clang__)
#    pragma clang diagnostic pop
#endif
    return script;
}

static ErrorOr<ByteBuffer, ByteString> copy_bytes(ReadonlyBytes bytes)
{
    auto buffer = ByteBuffer::copy(bytes);
    if (buffer.is_error())
        return ByteString::formatted("{}", buffer.error());
    return buffer.release_value();
}

ErrorOr<LocalResource, ByteString> load_about_page(URL::URL const& url, Optional<String> const& settings_font_family, Optional<u8> settings_font_size)
{
    // The scripts of a page that ENUMERATE_INTERNAL_URLS does not list would not run for a user who disabled scripting.
    // That is easy to miss, so such a page does not load at all.
    if (URL::is_webui_url(url)) {
        auto resource = Core::Resource::load_from_uri(ByteString::formatted("resource://ladybird/about-pages/{}.html", url.serialize_path()));
        if (!resource.is_error()) {
            auto bytes = resource.value()->data();
            ByteString initial_font_html;
            if (url.serialize_path().is_one_of("settings"sv, "about"sv, "newtab"sv) && (settings_font_family.has_value() || settings_font_size.has_value())) {
                StringBuilder css;
                if (settings_font_family.has_value()) {
                    css.append("--browser-ui-font-family: \""sv);
                    // Escape every code point for both the CSS string and the surrounding HTML raw text.
                    for (auto code_point : settings_font_family->code_points())
                        css.appendff("\\{:x} ", code_point);
                    css.append("\";"sv);
                }
                if (settings_font_size.has_value())
                    css.appendff("--browser-ui-font-size: {}px;", *settings_font_size);
                initial_font_html = StringView(bytes).replace("/* GRIBBLE_INITIAL_FONT */"sv, css.string_view(), ReplaceMode::FirstOnly);
                bytes = initial_font_html.bytes();
            }
            ByteString localized_html;
            if (!ui_messages().is_empty()) {
                localized_html = StringView(bytes).replace("<!-- GRIBBLE_UI_MESSAGES -->"sv, ui_messages(), ReplaceMode::FirstOnly);
                bytes = localized_html.bytes();
            }
            auto data = TRY(copy_bytes(bytes));
            return LocalResource {
                .data = move(data),
                .response_headers = HTTP::HeaderList::create({ { "Content-Type"sv, "text/html; charset=UTF-8"sv } }),
            };
        }
    }

    return ByteString::formatted("No such about page: {}", URL::percent_decode(url.serialize_path()));
}

static Optional<ByteString> resource_uri_of(URL::URL const& url)
{
    if (!url.host().has_value())
        return {};

    auto host = URL::percent_decode(url.serialized_host());
    if (host.is_empty() || host.is_one_of("."sv, ".."sv) || host.contains('/') || host.contains('\\') || host.contains('\0'))
        return {};

    auto path = URL::percent_decode(url.serialize_path());
    if (path.contains('\0'))
        return {};

    return ByteString::formatted("resource://{}{}", host, path);
}

ErrorOr<LocalResource, ByteString> load_resource(URL::URL const& url)
{
    auto resource_uri = resource_uri_of(url);
    if (!resource_uri.has_value())
        return ByteString::formatted("No such resource: {}", url);

    // Virtual sprite files reference individual indexed entries, never the complete pack.
    constexpr auto pack_prefix = "resource://ladybird/about-pages/newtab/emoji-assets/pack/"sv;
    StringView uri = *resource_uri;
    if (uri.starts_with(pack_prefix)) {
        auto name = uri.substring_view(pack_prefix.length());
        if (name.length() > 5 && name.ends_with(".webp"sv)) {
            auto index = name.substring_view(0, name.length() - 5).to_number<u32>(TrimWhitespace::No);
            if (index.has_value() && *index < Appearance::bundled_emoji_pack_count()) {
                auto bytes = Appearance::bundled_emoji_pack_image(*index);
                if (!bytes.is_empty()) {
                    return LocalResource {
                        .data = TRY(copy_bytes(bytes)),
                        .response_headers = HTTP::HeaderList::create({ { "Content-Type"sv, "image/webp"sv } }),
                    };
                }
            }
        }
        return ByteString::formatted("No such emoji: {}", url);
    }

    auto resource = Core::Resource::load_from_uri(*resource_uri);
    if (resource.is_error())
        return ByteString::formatted("{}", resource.error());
    auto resource_value = resource.release_value();

    if (resource_value->is_directory()) {
        auto page = load_file_directory_page(resource_value->filesystem_path());
        if (page.is_error())
            return ByteString::formatted("{}", page.error());
        auto data = TRY(copy_bytes(page.value().bytes()));
        return LocalResource {
            .data = move(data),
            .response_headers = HTTP::HeaderList::create({ { "Content-Type"sv, "text/html"sv } }),
        };
    }

    auto bytes = resource_value->data();
    ByteString effects;
    if (uri == "resource://ladybird/about-pages/newtab/effects.js"sv) {
        effects = StringView(bytes).replace("/* GRIBBLE_PACK_COUNT */ 0"sv, ByteString::number(Appearance::bundled_emoji_pack_count()), ReplaceMode::FirstOnly);
        bytes = effects.bytes();
    }
    auto data = TRY(copy_bytes(bytes));
    auto response_headers = response_headers_for_resource(url.file_path(), data.size(), resource_value->modified_time());
    return LocalResource {
        .data = move(data),
        .response_headers = move(response_headers),
    };
}

}
