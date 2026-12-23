/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Array.h>
#include <AK/OwnPtr.h>
#include <Compositor/RtxVideoUpscaler.h>
#include <Compositor/SkiaBackendContext.h>
#include <LibMediaCodecs/Color/CodingIndependentCodePoints.h>

#include <Compositor/RtxVideoUpscalerDirect3D.h>

#include <core/SkColorSpace.h>
#include <gpu/ganesh/GrBackendSurface.h>
#include <gpu/ganesh/GrDirectContext.h>
#include <gpu/ganesh/SkImageGanesh.h>
#include <gpu/ganesh/d3d/GrD3DBackendSurface.h>
#include <gpu/ganesh/d3d/GrD3DTypes.h>

namespace Compositor {

struct CachedRtxVideo {
    u64 sender_id { 0 };
    u64 frame_id { 0 };
    Gfx::IntSize size;
    sk_sp<SkImage> image;
};

struct RtxVideoState {
    AK_ALLOC_WITH_KMALLOC;

    RefPtr<Gfx::SkiaBackendContext> context;
    bool initialized { false };
    RtxVideoUpscalerDirect3D upscaler;
    Array<CachedRtxVideo, 2> frames;
    size_t next_frame { 0 };
    u64 next_attempt_ms { 0 };
};

static thread_local OwnPtr<RtxVideoState> s_rtx_video;

void clear_rtx_video_upscaler()
{
    s_rtx_video.clear();
}

sk_sp<SkImage> try_upscale_rtx_video(VideoFrameView const& frame, Gfx::SkiaBackendContext& context, Gfx::IntSize output_size)
{
    auto* sk_context = context.sk_context();
    if (!sk_context || sk_context->abandoned() || sk_context->backend() != GrBackendApi::kDirect3D)
        return nullptr;

    auto const& input = frame.pixels;
    auto const& color = cicp_of(frame);
    if (!pixels_are_in_surface(input) || !input.shared_texture || input.shared_texture_bit_depth != 8 || alpha_type_of(frame).has_value() || frame.bit_depth != 8
        || color.color_primaries() != Media::ColorPrimaries::BT709 || color.matrix_coefficients() != Media::MatrixCoefficients::BT709
        || color.transfer_characteristics() != Media::TransferCharacteristics::BT709
        || !Media::video_full_range_flag_valid(color.video_full_range_flag()))
        return nullptr;

    Gfx::IntSize input_size { input.surface_width, input.surface_height };
    constexpr int maximum_dimension = 4096;
    constexpr i64 maximum_pixels = 3840 * 2160;
    if (input_size.is_empty() || output_size.is_empty() || output_size.width() > maximum_dimension || output_size.height() > maximum_dimension
        || static_cast<i64>(output_size.width()) * output_size.height() > maximum_pixels
        || output_size.width() < input_size.width() || output_size.height() < input_size.height()
        || output_size == input_size
        || input_size.width() != static_cast<int>(frame.width) || input_size.height() != static_cast<int>(frame.height))
        return nullptr;

    auto& direct3d = context.direct3d_context();
    if (!s_rtx_video || s_rtx_video->context.ptr() != &context) {
        s_rtx_video = make<RtxVideoState>();
        s_rtx_video->context = &context;
        s_rtx_video->initialized = s_rtx_video->upscaler.initialize(*direct3d.adapter(), *direct3d.device());
    }
    if (!s_rtx_video->initialized)
        return nullptr;

    for (auto const& cached : s_rtx_video->frames) {
        if (cached.sender_id == frame.sender_id && cached.frame_id == frame.id && cached.size == output_size)
            return cached.image;
    }

    auto now_ms = GetTickCount64();
    if (now_ms < s_rtx_video->next_attempt_ms)
        return nullptr;

    auto output = s_rtx_video->upscaler.upscale(*direct3d.queue(), static_cast<HANDLE>(input.shared_texture),
        input_size.width(), input_size.height(), output_size.width(), output_size.height(),
        color.video_full_range_flag() == Media::VideoFullRangeFlag::Full);

    // Cache failed attempts for this frame too. A rejected interop request falls
    // back promptly even if the page repaints the same decoded frame repeatedly.
    auto& cached = s_rtx_video->frames[s_rtx_video->next_frame];
    s_rtx_video->next_frame = (s_rtx_video->next_frame + 1) % s_rtx_video->frames.size();
    cached = { frame.sender_id, frame.id, output_size, nullptr };
    if (!output) {
        s_rtx_video->next_attempt_ms = now_ms + 1000;
        return nullptr;
    }

    GrD3DTextureResourceInfo info;
    info.fResource.retain(output.Get());
    info.fResourceState = D3D12_RESOURCE_STATE_COMMON;
    info.fFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
    info.fLevelCount = 1;
    auto texture = GrBackendTextures::MakeD3D(output_size.width(), output_size.height(), info);
    auto& fence = s_rtx_video->upscaler.fence();
    fence.AddRef();
    cached.image = SkImages::BorrowTextureFrom(sk_context, texture, kTopLeft_GrSurfaceOrigin, kRGBA_8888_SkColorType, kOpaque_SkAlphaType,
        SkColorSpace::MakeRGB(SkNamedTransferFn::k2Dot2, SkNamedGamut::kSRGB),
        [](void* release_context) { static_cast<ID3D12Fence*>(release_context)->Release(); }, &fence);
    return cached.image;
}

}
