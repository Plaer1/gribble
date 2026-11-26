/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibWebCommon/Appearance/EmojiPack.h>
#include <LibWebCommon/RustFFI.h>

namespace Web::Appearance {

ReadonlyBytes emoji_pack_image(ReadonlyBytes pack, u32 seed)
{
    auto image = FFI::emoji_pack_find_image(pack, seed);
    if (!image.length)
        return {};
    return pack.slice(image.offset, image.length);
}

}
