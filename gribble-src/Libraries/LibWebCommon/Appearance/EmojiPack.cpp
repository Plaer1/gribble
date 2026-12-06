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
    auto image = FFI::emoji_pack_find_image(pack, seed);
    if (!image.length)
        return {};
    return pack.slice(image.offset, image.length);
}

ReadonlyBytes bundled_emoji_pack_image(u32 seed)
{
    // Bundled resources are immutable for the life of the process.
    static thread_local NeverDestroyed<RefPtr<Core::Resource>> pack { []() -> RefPtr<Core::Resource> {
        auto resource = Core::Resource::load_from_uri("resource://ladybird/about-pages/newtab/emoji-assets/notomoji.pack"sv);
        if (resource.is_error() || !resource.value()->is_file())
            return {};
        return resource.release_value();
    }() };
    return pack->ptr() ? emoji_pack_image((*pack)->data(), seed) : ReadonlyBytes {};
}

}
