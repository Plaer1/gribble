/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "MetalFx.h"
#include "MetalFxTemporal.h"
#include <Compositor/SkiaBackendContext.h>
#include <core/SkCanvas.h>
#include <core/SkColorSpace.h>
#include <core/SkImage.h>
#include <core/SkSurface.h>
#include <gpu/ganesh/GrBackendSurface.h>
#include <gpu/ganesh/GrDirectContext.h>
#include <gpu/ganesh/SkImageGanesh.h>
#include <gpu/ganesh/SkSurfaceGanesh.h>
#include <gpu/ganesh/mtl/GrMtlBackendSurface.h>
#include <gpu/ganesh/mtl/GrMtlTypes.h>
#include <ports/SkCFObject.h>

#import <Metal/Metal.h>
#import <MetalFX/MetalFX.h>

namespace Compositor {

MetalFxCapabilities metal_fx_capabilities(Gfx::SkiaBackendContext& backend)
{
    MetalFxCapabilities result;
    if (!backend.sk_context() || backend.sk_context()->abandoned())
        return result;
    auto device = (__bridge id<MTLDevice>)backend.metal_context().device();
    if (!device)
        return result;
    if (@available(macOS 13.0, *)) {
        result.spatial = [MTLFXSpatialScalerDescriptor supportsDevice:device];
        result.temporal = [MTLFXTemporalScalerDescriptor supportsDevice:device];
    }
#if __MAC_OS_X_VERSION_MAX_ALLOWED >= 260000
    if (@available(macOS 26.0, *)) {
        result.interpolation = [MTLFXFrameInterpolatorDescriptor supportsDevice:device];
        result.denoising = [MTLFXTemporalDenoisedScalerDescriptor supportsDevice:device];
    }
#endif
    return result;
}

static id<MTLTexture> make_texture(id<MTLDevice> device, SkISize size, MTLTextureUsage usage)
{
    auto* descriptor = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:size.width() height:size.height() mipmapped:NO];
    descriptor.storageMode = MTLStorageModePrivate;
    descriptor.usage = usage;
    return [[device newTextureWithDescriptor:descriptor] autorelease];
}

static GrBackendTexture backend_texture(id<MTLTexture> texture)
{
    GrMtlTextureInfo info;
    info.fTexture = sk_ret_cfp((__bridge void const*)texture);
    return GrBackendTextures::MakeMtl(texture.width, texture.height, skgpu::Mipmapped::kNo, info);
}

struct MetalFxSpatial::State {
    ~State() { [scaler release]; }

    id<MTLFXSpatialScaler> scaler { nil };
    sk_sp<SkSurface> input;
    sk_sp<SkImage> result;
    uint32_t source_id { 0 };
};

MetalFxSpatial::~MetalFxSpatial()
{
    reset();
}

void MetalFxSpatial::reset()
{
    delete m_state;
    m_state = nullptr;
}

bool MetalFxSpatial::draw(Gfx::SkiaBackendContext& backend, SkCanvas& canvas, SkImage const& image, SkRect source, SkRect destination, SkISize output, SkPaint const& paint)
{
    auto* context = backend.sk_context();
    if (!context || context != canvas.recordingContext() || context->abandoned() || image.isProtected() || !image.isOpaque()
        || !image.isTextureBacked() || !source.isFinite() || source.isEmpty() || source.left() != 0 || source.top() != 0
        || source.width() > image.width() || source.height() > image.height() || output.isEmpty()
        || output.width() <= source.width() || output.height() <= source.height()
        || static_cast<int64_t>(output.width()) * output.height() > 3840 * 2160
        || !backend.can_hold_texture_of_size({ output.width(), output.height() }))
        return false;

    auto input = source.round().size();
    if (input.isEmpty() || source != SkRect::MakeSize(SkSize::Make(input)))
        return false;

    @autoreleasepool {
        auto device = (__bridge id<MTLDevice>)backend.metal_context().device();
        auto queue = (__bridge id<MTLCommandQueue>)backend.metal_context().queue();
        if (!device || !queue || queue.device != device)
            return false;

        if (m_state && (m_state->input->recordingContext() != context || m_state->input->width() != input.width() || m_state->input->height() != input.height() || m_state->scaler.outputWidth != static_cast<NSUInteger>(output.width()) || m_state->scaler.outputHeight != static_cast<NSUInteger>(output.height())))
            reset();

        if (!m_state) {
            if (![MTLFXSpatialScalerDescriptor supportsDevice:device])
                return false;
            auto* descriptor = [[[MTLFXSpatialScalerDescriptor alloc] init] autorelease];
            descriptor.inputWidth = input.width();
            descriptor.inputHeight = input.height();
            descriptor.outputWidth = output.width();
            descriptor.outputHeight = output.height();
            descriptor.colorTextureFormat = MTLPixelFormatRGBA8Unorm;
            descriptor.outputTextureFormat = MTLPixelFormatRGBA8Unorm;
            descriptor.colorProcessingMode = MTLFXSpatialScalerColorProcessingModePerceptual;
            auto scaler = [descriptor newSpatialScalerWithDevice:device];
            if (!scaler)
                return false;
            scaler.colorTexture = make_texture(device, input, scaler.colorTextureUsage | MTLTextureUsageRenderTarget);
            auto surface = scaler.colorTexture ? SkSurfaces::WrapBackendTexture(context, backend_texture(scaler.colorTexture), kTopLeft_GrSurfaceOrigin,
                                                     1, kRGBA_8888_SkColorType, SkColorSpace::MakeSRGB(), nullptr)
                                               : nullptr;
            if (!surface) {
                [scaler release];
                return false;
            }
            m_state = new State { scaler, move(surface), {}, 0 };
        }

        // Tiles of the same source share the result. A new source needs a fresh
        // output because Skia may still have pending reads from the old one.
        if (!m_state->result || m_state->source_id != image.uniqueID()) {
            auto scaler = m_state->scaler;
            auto texture = make_texture(device, output, scaler.outputTextureUsage | MTLTextureUsageShaderRead);
            if (!texture)
                return false;
            auto result = SkImages::BorrowTextureFrom(context, backend_texture(texture), kTopLeft_GrSurfaceOrigin, kRGBA_8888_SkColorType, kOpaque_SkAlphaType, SkColorSpace::MakeSRGB());
            if (!result)
                return false;

            // Skia and MetalFX submit to the same queue. Encode the color
            // conversion and visible crop first, with no CPU wait or readback.
            auto* surface = m_state->input.get();
            surface->getCanvas()->drawImageRect(&image, source, source, SkSamplingOptions(), nullptr, SkCanvas::kStrict_SrcRectConstraint);
            context->flush(surface);
            if (!context->submit())
                return false;
            auto buffer = [queue commandBuffer];
            if (!buffer)
                return false;
            scaler.outputTexture = texture;
            [scaler encodeToCommandBuffer:buffer];
            [buffer commit];
            m_state->result = move(result);
            m_state->source_id = image.uniqueID();
        }
        canvas.drawImageRect(m_state->result.get(), destination, SkSamplingOptions(SkFilterMode::kLinear), &paint);
        return true;
    }
}

struct MetalFxTemporal::State {
    ~State()
    {
        [queue release];
        [scaler release];
        [interpolator release];
    }

    id<MTLCommandQueue> queue { nil };
    id scaler { nil };
    bool denoising { false };
    id interpolator { nil };
    TemporalUpscalingFrame previous {};
};

MetalFxTemporal::~MetalFxTemporal()
{
    reset();
}

void MetalFxTemporal::reset()
{
    delete m_state;
    m_state = nullptr;
}

MetalFxTemporal::Output MetalFxTemporal::encode(id<MTLCommandBuffer> buffer, TemporalUpscalingFrame const& frame, id<MTLTexture> color, id<MTLTexture> depth, id<MTLTexture> motion, bool interpolate, Materials const* materials)
{
    auto device = buffer.device;
    auto valid = [&](id<MTLTexture> texture, MTLPixelFormat format) {
        return texture.device == device && texture.textureType == MTLTextureType2D && texture.pixelFormat == format
            && texture.width == frame.render_width && texture.height == frame.render_height
            && texture.storageMode == MTLStorageModePrivate && texture.hazardTrackingMode == MTLHazardTrackingModeTracked
            && !texture.framebufferOnly && (texture.usage & MTLTextureUsageShaderRead);
    };
    auto finite_matrix = [](simd_float4x4 const& matrix) {
        for (auto const& column : matrix.columns) {
            for (unsigned row = 0; row < 4; ++row) {
                if (!std::isfinite(column[row]))
                    return false;
            }
        }
        return true;
    };
    if (!device || buffer.status != MTLCommandBufferStatusNotEnqueued || !buffer.retainedReferences || !frame.is_valid(interpolate && !materials)
        || (materials && (!finite_matrix(materials->world_to_view) || !finite_matrix(materials->view_to_clip)))
        || frame.output_width > 8192 || frame.output_height > 8192
        || uint64_t { frame.render_width } * frame.output_height != uint64_t { frame.render_height } * frame.output_width
        || !valid(color, MTLPixelFormatRGBA16Float) || !valid(depth, MTLPixelFormatR32Float) || !valid(motion, MTLPixelFormatRG16Float)) {
        reset();
        return {};
    }

    bool native = frame.output_width == frame.render_width;
    bool consecutive = m_state && m_state->denoising == (materials != nullptr) && m_state->queue == buffer.commandQueue && frame.continues(m_state->previous);
    if (!consecutive)
        reset();
    auto configure = [&](auto* descriptor) {
        descriptor.inputWidth = frame.render_width;
        descriptor.inputHeight = frame.render_height;
        descriptor.outputWidth = frame.output_width;
        descriptor.outputHeight = frame.output_height;
        descriptor.colorTextureFormat = color.pixelFormat;
        descriptor.depthTextureFormat = depth.pixelFormat;
        descriptor.motionTextureFormat = motion.pixelFormat;
        descriptor.outputTextureFormat = color.pixelFormat;
        descriptor.autoExposureEnabled = YES;
    };
    if (!m_state) {
        id scaler = nil;
        auto ratio = static_cast<float>(frame.output_width) / frame.render_width;
        if (materials) {
#if __MAC_OS_X_VERSION_MAX_ALLOWED >= 260000
            if (@available(macOS 26, *)) {
                if (![MTLFXTemporalDenoisedScalerDescriptor supportsDevice:device]
                    || ratio < [MTLFXTemporalDenoisedScalerDescriptor supportedInputContentMinScaleForDevice:device]
                    || ratio > [MTLFXTemporalDenoisedScalerDescriptor supportedInputContentMaxScaleForDevice:device])
                    return {};
                auto* descriptor = [[[MTLFXTemporalDenoisedScalerDescriptor alloc] init] autorelease];
                configure(descriptor);
                descriptor.diffuseAlbedoTextureFormat = MTLPixelFormatRGBA16Float;
                descriptor.specularAlbedoTextureFormat = MTLPixelFormatRGBA16Float;
                descriptor.normalTextureFormat = MTLPixelFormatRGBA16Float;
                descriptor.roughnessTextureFormat = MTLPixelFormatR16Float;
                scaler = [descriptor newTemporalDenoisedScalerWithDevice:device];
            }
#endif
        } else if (!native) {
            if (![MTLFXTemporalScalerDescriptor supportsDevice:device])
                return {};
            if (@available(macOS 14, *)) {
                if (ratio < [MTLFXTemporalScalerDescriptor supportedInputContentMinScaleForDevice:device]
                    || ratio > [MTLFXTemporalScalerDescriptor supportedInputContentMaxScaleForDevice:device])
                    return {};
            }
            auto* descriptor = [[[MTLFXTemporalScalerDescriptor alloc] init] autorelease];
            configure(descriptor);
            scaler = [descriptor newTemporalScalerWithDevice:device];
        }
        if (!scaler && !native)
            return {};
        m_state = new State { [buffer.commandQueue retain], scaler, materials != nullptr, nil, {} };
    }

    id scaler = m_state->scaler;
    auto has_usage = [](id<MTLTexture> input, MTLTextureUsage required) { return (input.usage & required) == required; };
    if (!has_usage(color, [scaler colorTextureUsage]) || !has_usage(motion, [scaler motionTextureUsage]) || !has_usage(depth, [scaler depthTextureUsage])) {
        reset();
        return {};
    }

    auto texture = [&](MTLTextureUsage usage) {
        auto* d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:color.pixelFormat width:frame.output_width height:frame.output_height mipmapped:NO];
        d.storageMode = MTLStorageModePrivate;
        d.usage = usage | MTLTextureUsageShaderRead;
        return [[device newTextureWithDescriptor:d] autorelease];
    };

    if (!interpolate) {
        [m_state->interpolator release];
        m_state->interpolator = nil;
    }
    auto usage = [scaler outputTextureUsage];
#if __MAC_OS_X_VERSION_MAX_ALLOWED >= 260000
    if (@available(macOS 26, *)) {
        if (interpolate && !m_state->interpolator && [MTLFXFrameInterpolatorDescriptor supportsDevice:device]) {
            auto* descriptor = [[[MTLFXFrameInterpolatorDescriptor alloc] init] autorelease];
            descriptor.inputWidth = frame.render_width;
            descriptor.inputHeight = frame.render_height;
            descriptor.outputWidth = frame.output_width;
            descriptor.outputHeight = frame.output_height;
            descriptor.colorTextureFormat = color.pixelFormat;
            descriptor.outputTextureFormat = color.pixelFormat;
            descriptor.depthTextureFormat = depth.pixelFormat;
            descriptor.motionTextureFormat = motion.pixelFormat;
            descriptor.scaler = scaler;
            m_state->interpolator = [descriptor newFrameInterpolatorWithDevice:device];
        }
        id<MTLFXFrameInterpolator> interpolator = m_state->interpolator;
        usage |= interpolator.colorTextureUsage;
    }
#endif

    if (native && !m_state->interpolator)
        return {};
    auto scaled = texture(usage);
    if (!scaled) {
        reset();
        return {};
    }
    auto bind = [&](auto effect) {
        effect.colorTexture = color;
        effect.depthTexture = depth;
        effect.motionTexture = motion;
        effect.outputTexture = scaled;
        effect.jitterOffsetX = frame.jitter_x;
        effect.jitterOffsetY = frame.jitter_y;
        effect.motionVectorScaleX = frame.motion_vector_scale_x;
        effect.motionVectorScaleY = frame.motion_vector_scale_y;
        effect.preExposure = frame.pre_exposure;
        effect.depthReversed = frame.reversed_depth;
    };

    if (native) {
        // Keep an immutable previous input even when the producer reuses color.
        auto blit = [buffer blitCommandEncoder];
        if (!blit) {
            reset();
            return {};
        }
        [blit copyFromTexture:color
                  sourceSlice:0
                  sourceLevel:0
                 sourceOrigin:MTLOriginMake(0, 0, 0)
                   sourceSize:MTLSizeMake(color.width, color.height, 1)
                    toTexture:scaled
             destinationSlice:0
             destinationLevel:0
            destinationOrigin:MTLOriginMake(0, 0, 0)];
        [blit endEncoding];
    } else if (materials) {
#if __MAC_OS_X_VERSION_MAX_ALLOWED >= 260000
        if (@available(macOS 26, *)) {
            id<MTLFXTemporalDenoisedScaler> effect = scaler;
            if (!valid(materials->diffuse_albedo, MTLPixelFormatRGBA16Float) || !valid(materials->specular_albedo, MTLPixelFormatRGBA16Float)
                || !valid(materials->normal, MTLPixelFormatRGBA16Float) || !valid(materials->roughness, MTLPixelFormatR16Float)
                || !has_usage(materials->diffuse_albedo, effect.diffuseAlbedoTextureUsage) || !has_usage(materials->specular_albedo, effect.specularAlbedoTextureUsage)
                || !has_usage(materials->normal, effect.normalTextureUsage) || !has_usage(materials->roughness, effect.roughnessTextureUsage)) {
                reset();
                return {};
            }
            bind(effect);
            effect.diffuseAlbedoTexture = materials->diffuse_albedo;
            effect.specularAlbedoTexture = materials->specular_albedo;
            effect.normalTexture = materials->normal;
            effect.roughnessTexture = materials->roughness;
            effect.worldToViewMatrix = materials->world_to_view;
            effect.viewToClipMatrix = materials->view_to_clip;
            effect.shouldResetHistory = !consecutive;
            [effect encodeToCommandBuffer:buffer];
        }
#endif
    } else {
        id<MTLFXTemporalScaler> effect = scaler;
        bind(effect);
        effect.reset = !consecutive;
        [effect encodeToCommandBuffer:buffer];
    }
    m_state->previous = frame;

    Output output { scaled, nil };
#if __MAC_OS_X_VERSION_MAX_ALLOWED >= 260000
    if (@available(macOS 26, *)) {
        id<MTLFXFrameInterpolator> interpolator = m_state->interpolator;
        if (interpolator) {
            auto intermediate = texture(interpolator.outputTextureUsage);
            if (!intermediate || (motion.usage & interpolator.motionTextureUsage) != interpolator.motionTextureUsage
                || (depth.usage & interpolator.depthTextureUsage) != interpolator.depthTextureUsage) {
                [m_state->interpolator release];
                m_state->interpolator = nil;
                return output;
            }
            auto previous = interpolator.colorTexture;
            interpolator.shouldResetHistory = !previous;
            interpolator.prevColorTexture = previous ?: scaled;
            interpolator.colorTexture = scaled;
            interpolator.depthTexture = depth;
            interpolator.motionTexture = motion;
            interpolator.motionVectorScaleX = frame.motion_vector_scale_x * frame.output_width / frame.render_width;
            interpolator.motionVectorScaleY = frame.motion_vector_scale_y * frame.output_height / frame.render_height;
            interpolator.jitterOffsetX = frame.jitter_x;
            interpolator.jitterOffsetY = frame.jitter_y;
            interpolator.depthReversed = frame.reversed_depth;
            interpolator.nearPlane = frame.near_plane;
            interpolator.farPlane = frame.far_plane;
            interpolator.deltaTime = frame.delta_ms * 0.001f;
            interpolator.fieldOfView = frame.vertical_fov_radians * (180.0f / 3.14159265f);
            interpolator.aspectRatio = static_cast<float>(frame.output_width) / frame.output_height;
            interpolator.outputTexture = intermediate;
            [interpolator encodeToCommandBuffer:buffer];
            if (previous)
                output.intermediate = intermediate;
        }
    }
#endif
    return output;
}

}
