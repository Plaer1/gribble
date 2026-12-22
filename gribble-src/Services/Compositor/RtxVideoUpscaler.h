/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <LibGfx/Size.h>
#include <core/SkImage.h>

namespace Gfx {
class SkiaBackendContext;
}

namespace Media {
class VideoFrame;
}

namespace Compositor {

sk_sp<SkImage> try_upscale_rtx_video(Media::VideoFrame const&, Gfx::SkiaBackendContext&, Gfx::IntSize output_size);
void clear_rtx_video_upscaler();

}
