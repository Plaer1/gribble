/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/JsonValue.h>
#include <AK/Span.h>
#include <AK/String.h>
#include <AK/StringView.h>
#include <LibWebCommon/Appearance/PageAppearance.h>
#include <LibWebCommon/RustFFI.h>

namespace Web::Appearance {

FFI::WindowBackdropScene* create_window_backdrop_scene(FFI::BackdropOptions const& options, size_t count, size_t sprite_count)
{
    return FFI::window_backdrop_create_scene(options, count, sprite_count);
}

void destroy_window_backdrop_scene(FFI::WindowBackdropScene* scene)
{
    FFI::window_backdrop_destroy_scene(scene);
}

size_t draw_window_backdrop_sprites(FFI::WindowBackdropScene* scene, double time, bool advance, ReadonlySpan<FFI::BackdropSprite> sprites, Span<FFI::SpriteDrawC> draws)
{
    return FFI::window_backdrop_sprite_draws(scene, time, advance, sprites.data(), sprites.size(), draws.data(), draws.size());
}

static constexpr size_t MAX_APPEARANCE_REQUEST_BYTES = 8 * 1024 * 1024;

ErrorOr<AK::JsonValue> process(AK::JsonValue const& request)
{
    auto serialized = request.serialized();
    if (serialized.bytes().size() > MAX_APPEARANCE_REQUEST_BYTES)
        return Error::from_string_literal("Appearance policy request exceeds 8 MiB");

    String result;
    FFI::page_appearance_process(serialized.bytes(), &result, [](void* context, AK::ReadonlySpan<u8> bytes) {
        auto parsed = String::from_utf8(StringView(bytes));
        if (parsed.is_error())
            return;
        *static_cast<String*>(context) = parsed.release_value();
    });
    if (result.is_empty())
        return Error::from_string_literal("Appearance policy returned no response");
    return AK::JsonValue::from_string(result);
}

}
