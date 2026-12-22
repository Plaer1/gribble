/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

// Standalone macOS smoke test. Link against compositorservice and MetalFX.
#include <Compositor/MetalFx.h>
#include <Compositor/MetalFxTemporal.h>
#include <Compositor/SkiaBackendContext.h>
#import <Metal/Metal.h>
#import <MetalFX/MetalFX.h>
#include <core/SkCanvas.h>
#include <core/SkColorSpace.h>
#include <core/SkImage.h>
#include <core/SkSurface.h>
#include <gpu/ganesh/GrDirectContext.h>
#include <gpu/ganesh/SkSurfaceGanesh.h>

static bool check_temporal(id<MTLCommandQueue> queue, bool interpolate, bool native = false, bool denoise = false)
{
    auto device = queue.device;
    auto texture = [&](MTLPixelFormat format) {
        auto* descriptor = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format width:640 height:360 mipmapped:NO];
        descriptor.storageMode = MTLStorageModePrivate;
        descriptor.usage = MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget;
        return [[device newTextureWithDescriptor:descriptor] autorelease];
    };
    auto color = texture(MTLPixelFormatRGBA16Float);
    auto depth = texture(MTLPixelFormatR32Float);
    auto motion = texture(MTLPixelFormatRG16Float);
    auto readback = [[device newBufferWithLength:512 options:MTLResourceStorageModeShared] autorelease];
    if (!color || !depth || !motion || !readback)
        return false;

    Compositor::MetalFxTemporal temporal;
    Compositor::TemporalUpscalingFrame frame { 1, 1, 1, 640, 360, 1280, 720, 0, 0, 1, 1, 1.0f, 0.1f, 100.0f, 16.67f, 1.0f };
    if (native) {
        frame.output_width = frame.render_width;
        frame.output_height = frame.render_height;
    }
    Compositor::MetalFxTemporal::Materials materials {};
    if (denoise) {
        materials.diffuse_albedo = texture(MTLPixelFormatRGBA16Float);
        materials.specular_albedo = texture(MTLPixelFormatRGBA16Float);
        materials.normal = texture(MTLPixelFormatRGBA16Float);
        materials.roughness = texture(MTLPixelFormatR16Float);
        materials.world_to_view = matrix_identity_float4x4;
        auto y_scale = 1.0f / tanf(frame.vertical_fov_radians * 0.5f);
        auto z_scale = frame.far_plane / (frame.near_plane - frame.far_plane);
        materials.view_to_clip = simd_matrix(simd_make_float4(y_scale * 360 / 640, 0, 0, 0), simd_make_float4(0, y_scale, 0, 0),
            simd_make_float4(0, 0, z_scale, -1), simd_make_float4(0, 0, frame.near_plane * z_scale, 0));
    }
    printf("native=%d denoise=%d\n", native, denoise);
    if (temporal.encode([queue commandBuffer], frame, color, motion, depth, interpolate).scaled)
        return false;

    for (auto number : { 1u, 2u, 4u }) {
        frame.frame_number = number;
        auto buffer = [queue commandBuffer];
        // A single static plane at constant depth, no camera movement.
        auto* pass = [MTLRenderPassDescriptor renderPassDescriptor];
        auto clear = [&](unsigned index, id<MTLTexture> target, MTLClearColor value) {
            auto* attachment = pass.colorAttachments[index];
            attachment.texture = target;
            attachment.loadAction = MTLLoadActionClear;
            attachment.storeAction = MTLStoreActionStore;
            attachment.clearColor = value;
        };
        clear(0, color, MTLClearColorMake(1, 0, 0, 1));
        clear(1, depth, MTLClearColorMake(0.5, 0, 0, 0));
        clear(2, motion, MTLClearColorMake(0, 0, 0, 0));
        if (denoise) {
            clear(3, materials.diffuse_albedo, MTLClearColorMake(1, 0, 0, 1));
            clear(4, materials.specular_albedo, MTLClearColorMake(0, 0, 0, 1));
            clear(5, materials.normal, MTLClearColorMake(0, 0, 1, 1));
            clear(6, materials.roughness, MTLClearColorMake(1, 0, 0, 0));
        }
        [[buffer renderCommandEncoderWithDescriptor:pass] endEncoding];
        auto output = temporal.encode(buffer, frame, color, depth, motion, interpolate, denoise ? &materials : nullptr);
        printf("frame=%u scaled=%d interpolated=%d\n", number, output.scaled != nil, output.intermediate != nil);
        if (!output.scaled || (output.intermediate != nil) != (interpolate && number == 2))
            return false;
        auto blit = [buffer blitCommandEncoder];
        auto sample = [&](id<MTLTexture> target, NSUInteger offset) {
            [blit copyFromTexture:target
                             sourceSlice:0
                             sourceLevel:0
                            sourceOrigin:MTLOriginMake(600, 330, 0)
                              sourceSize:MTLSizeMake(1, 1, 1)
                                toBuffer:readback
                       destinationOffset:offset
                  destinationBytesPerRow:256
                destinationBytesPerImage:256];
        };
        sample(output.scaled, 0);
        if (output.intermediate)
            sample(output.intermediate, 256);
        [blit endEncoding];
        [buffer commit];
        [buffer waitUntilCompleted];
        if (buffer.status != MTLCommandBufferStatusCompleted)
            return false;
        auto red = [&](unsigned index) {
            auto* pixel = static_cast<_Float16*>(readback.contents) + index;
            return pixel[0] > 0.8 && pixel[1] < 0.1 && pixel[2] < 0.1;
        };
        if (!red(0) || (output.intermediate && !red(128)))
            return false;
    }
    return true;
}

int main()
{
    @autoreleasepool {
        auto backend = Gfx::SkiaBackendContext::create_independent_gpu_backend();
        if (!backend)
            return 77;
        auto support = Compositor::metal_fx_capabilities(*backend);
        printf("MetalFX spatial=%d temporal=%d interpolation=%d\n", support.spatial, support.temporal, support.interpolation);
        if (!support.spatial)
            return 77;

        auto make_surface = [&](int width, int height, SkAlphaType alpha) {
            return SkSurfaces::RenderTarget(backend->sk_context(), skgpu::Budgeted::kNo, SkImageInfo::Make(width, height, kRGBA_8888_SkColorType, alpha, SkColorSpace::MakeSRGB()));
        };
        auto input = make_surface(640, 360, kOpaque_SkAlphaType);
        auto output = make_surface(1280, 720, kPremul_SkAlphaType);
        if (!input || !output)
            return 1;
        Compositor::MetalFxSpatial scaler;
        auto draw = [&](SkImage const& image, SkISize size) {
            return scaler.draw(*backend, *output->getCanvas(), image, SkRect::MakeWH(640, 360), SkRect::MakeWH(1280, 720), size, {});
        };
        if (draw(*output->makeImageSnapshot(), { 1280, 720 }) || draw(*input->makeImageSnapshot(), { 640, 360 }))
            return 2;
        for (auto color : { SK_ColorRED, SK_ColorGREEN }) {
            input->getCanvas()->clear(color);
            auto source = input->makeImageSnapshot();
            if (!source || !draw(*source, { 1280, 720 }) || !draw(*source, { 1280, 720 }))
                return 3;
            uint32_t pixel = 0;
            if (!output->readPixels(SkImageInfo::Make(1, 1, kBGRA_8888_SkColorType, kPremul_SkAlphaType), &pixel, 4, 500, 250) || pixel != color) {
                printf("Unexpected pixel %08x (expected %08x)\n", pixel, color);
                return 4;
            }
        }
        scaler.reset();
        puts("Spatial pass and cache refresh OK");
        if (support.temporal && !check_temporal((__bridge id<MTLCommandQueue>)backend->metal_context().queue(), support.interpolation))
            return 5;
        if (support.interpolation && !check_temporal((__bridge id<MTLCommandQueue>)backend->metal_context().queue(), true, true))
            return 6;
        if (support.denoising && !check_temporal((__bridge id<MTLCommandQueue>)backend->metal_context().queue(), support.interpolation, false, true))
            return 7;
    }
    return 0;
}
