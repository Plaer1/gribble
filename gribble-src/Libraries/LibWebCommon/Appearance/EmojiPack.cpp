/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/NeverDestroyed.h>
#include <AK/RefPtr.h>
#include <LibCore/Resource.h>
#include <LibWebCommon/Appearance/EmojiPack.h>
#include <LibWebCommon/RustFFI.h>

namespace Web::Appearance {

ReadonlyBytes emoji_pack_image(ReadonlyBytes pack, u32 seed)
{
    if (pack.is_empty())
        return {};
    auto image = FFI::emoji_pack_find_image(pack, seed);
    if (!image.length)
        return {};
    return pack.slice(image.offset, image.length);
}

static ReadonlyBytes bundled_emoji_pack()
{
    // Bundled resources are immutable for the life of the process.
    static thread_local NeverDestroyed<RefPtr<Core::Resource>> pack { []() -> RefPtr<Core::Resource> {
        auto resource = Core::Resource::load_from_uri("resource://ladybird/about-pages/newtab/emoji-assets/notomoji.pack"sv);
        if (resource.is_error() || !resource.value()->is_file())
            return {};
        return resource.release_value();
    }() };
    return pack->ptr() ? (*pack)->data() : ReadonlyBytes {};
}

u32 bundled_emoji_pack_count()
{
    auto pack = bundled_emoji_pack();
    return pack.is_empty() ? 0 : FFI::emoji_pack_count(pack);
}

ReadonlyBytes bundled_emoji_pack_image(u32 seed)
{
    return emoji_pack_image(bundled_emoji_pack(), seed);
}

}
