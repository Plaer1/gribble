/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/JsonValue.h>
#include <AK/Span.h>
#include <LibWebCommon/Export.h>

namespace Web::FFI {

struct BackdropOptions;
struct BackdropSprite;
struct SpriteDrawC;
struct WindowBackdropScene;

}

namespace Web::Appearance {

WEBCOMMON_API FFI::WindowBackdropScene* create_window_backdrop_scene(FFI::BackdropOptions const&, size_t count, size_t sprite_count);
WEBCOMMON_API void destroy_window_backdrop_scene(FFI::WindowBackdropScene*);
WEBCOMMON_API size_t draw_window_backdrop_sprites(FFI::WindowBackdropScene*, double time, bool advance, ReadonlySpan<FFI::BackdropSprite>, Span<FFI::SpriteDrawC>);

// Bounded, side-effect-free native appearance policy. Compatibility data is
// supplied by the browser service; this API never performs network or file I/O.
WEBCOMMON_API ErrorOr<AK::JsonValue> process(AK::JsonValue const& request);

}
