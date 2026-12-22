/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "FidelityFx.h"
#include <algorithm>
#include <framegeneration/include/ffx_framegeneration.h>
#include <string_view>
#include <upscalers/include/ffx_upscale.h>

namespace Compositor {

static bool complete(ffxFunctions const& api)
{
    return api.Query && api.Dispatch && api.Configure && api.CreateContext && api.DestroyContext;
}

FidelityFx::Providers FidelityFx::probe(ffxFunctions const& api, void* device, Effect effect)
{
    if (!complete(api) || !device)
        return {};

    ffxQueryDescGetVersions query {};
    query.header.type = FFX_API_QUERY_DESC_TYPE_GET_VERSIONS;
    query.createDescType = effect == Effect::Upscale ? FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE : FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION;
    query.device = device;
    uint64_t count = 0;
    query.outputCount = &count;
    std::array<uint64_t, 32> ids {};
    std::array<char const*, 32> names {};
    if (api.Query(nullptr, &query.header) != FFX_API_RETURN_OK || !count || count > ids.size())
        return {};
    query.versionIds = ids.data();
    query.versionNames = names.data();
    if (api.Query(nullptr, &query.header) != FFX_API_RETURN_OK || count > ids.size())
        return {};

    // ABI version and provider version are independent. Keep the loader's
    // priority within each supported family, ignoring unknown providers.
    Providers found;
    for (size_t i = 0; i < count; ++i) {
        if (!names[i] || !ids[i])
            continue;
        std::string_view name(names[i]);
        if (!found.fsr3 && name.starts_with("3.1."))
            found.fsr3 = ids[i];
        if (!found.fsr4 && name.starts_with("4."))
            found.fsr4 = ids[i];
    }
    return found;
}

FidelityFx::FidelityFx(ffxFunctions const& api, Effect effect, TemporalUpscalingFrame const& frame)
    : m_api(api)
    , m_effect(effect)
    , m_previous(frame)
{
    m_previous.frame_number = 0;
}

FidelityFx::~FidelityFx()
{
    if (m_context)
        m_api.DestroyContext(&m_context, nullptr);
}

std::unique_ptr<FidelityFx> FidelityFx::create(ffxFunctions const& api, ffxCreateContextDescHeader& backend, Effect effect, uint64_t provider, TemporalUpscalingFrame const& frame)
{
    if (!provider || !complete(api) || !frame.is_valid(effect == Effect::Interpolate) || backend.pNext)
        return {};
    auto self = std::unique_ptr<FidelityFx>(new FidelityFx(api, effect, frame));
    ffxOverrideVersion selected { { FFX_API_DESC_TYPE_OVERRIDE_VERSION, &backend }, provider };
    FfxApiDimensions2D render { frame.render_width, frame.render_height };
    FfxApiDimensions2D display { frame.output_width, frame.output_height };
    ffxReturnCode_t status;
    if (effect == Effect::Upscale) {
        ffxCreateContextDescUpscaleVersion version { { FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE_VERSION, &selected.header }, FFX_UPSCALER_VERSION };
        ffxCreateContextDescUpscale desc {};
        desc.header = { FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE, &version.header };
        desc.maxRenderSize = render;
        desc.maxUpscaleSize = display;
        desc.flags = FFX_UPSCALE_ENABLE_AUTO_EXPOSURE;
        if (frame.reversed_depth)
            desc.flags |= FFX_UPSCALE_ENABLE_DEPTH_INVERTED;
        status = api.CreateContext(&self->m_context, &desc.header, nullptr);
    } else {
        ffxCreateContextDescFrameGenerationVersion version { { FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION_VERSION, &selected.header }, FFX_FRAMEGENERATION_VERSION };
        ffxCreateContextDescFrameGeneration desc {};
        desc.header = { FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION, &version.header };
        desc.maxRenderSize = render;
        desc.displaySize = display;
        desc.backBufferFormat = FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM;
        if (frame.reversed_depth)
            desc.flags |= FFX_FRAMEGENERATION_ENABLE_DEPTH_INVERTED;
        status = api.CreateContext(&self->m_context, &desc.header, nullptr);
    }
    if (status != FFX_API_RETURN_OK || !self->m_context)
        return {};
    ffxQueryGetProviderVersion actual {};
    actual.header.type = FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION;
    if (api.Query(&self->m_context, &actual.header) != FFX_API_RETURN_OK || actual.versionId != provider)
        return {};
    return self;
}

static bool texture(FfxApiResource const& image, uint32_t format, uint32_t width, uint32_t height, bool output = false)
{
    auto const& desc = image.description;
    return image.resource && desc.type == FFX_API_RESOURCE_TYPE_TEXTURE2D
        && desc.width == width && desc.height == height && desc.depth == 1
        && desc.format == format && desc.mipCount == 1
        && (output ? (desc.usage & FFX_API_RESOURCE_USAGE_UAV) && image.state == FFX_API_RESOURCE_STATE_UNORDERED_ACCESS
                   : image.state == FFX_API_RESOURCE_STATE_COMPUTE_READ || image.state == FFX_API_RESOURCE_STATE_PIXEL_COMPUTE_READ);
}

static bool valid_pose(FidelityFx::Camera const& camera)
{
    auto dot = [](auto const& a, auto const& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; };
    auto unit = [&](auto const& v) { return std::abs(dot(v, v) - 1.f) < .001f; };
    auto perpendicular = [&](auto const& a, auto const& b) { return std::abs(dot(a, b)) < .001f; };
    return std::all_of(camera.position.begin(), camera.position.end(), [](float x) { return std::isfinite(x); })
        && unit(camera.right) && unit(camera.up) && unit(camera.forward)
        && perpendicular(camera.up, camera.right) && perpendicular(camera.up, camera.forward) && perpendicular(camera.right, camera.forward);
}

FidelityFx::Result FidelityFx::record(TemporalUpscalingFrame const& frame, Inputs const& images)
{
    if (m_failed)
        return Result::BackendError;
    bool const generate = m_effect == Effect::Interpolate;
    auto format = generate ? FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM : FFX_API_SURFACE_FORMAT_R16G16B16A16_FLOAT;
    if (!frame.is_valid(generate) || !images.command_list
        || frame.document_id != m_previous.document_id || frame.surface_generation != m_previous.surface_generation
        || frame.frame_number <= m_previous.frame_number || frame.reversed_depth != m_previous.reversed_depth
        || frame.render_width != m_previous.render_width || frame.render_height != m_previous.render_height
        || frame.output_width != m_previous.output_width || frame.output_height != m_previous.output_height
        || !texture(images.color, format, generate ? frame.output_width : frame.render_width, generate ? frame.output_height : frame.render_height)
        || !texture(images.depth, FFX_API_SURFACE_FORMAT_R32_FLOAT, frame.render_width, frame.render_height)
        || !texture(images.motion, FFX_API_SURFACE_FORMAT_R16G16_FLOAT, frame.render_width, frame.render_height)
        || !texture(images.output, format, frame.output_width, frame.output_height, true)
        || images.output.resource == images.color.resource || images.output.resource == images.depth.resource || images.output.resource == images.motion.resource
        || (generate && (!images.camera || !valid_pose(*images.camera))))
        return Result::InvalidFrame;

    bool reset = !m_previous.frame_number || !frame.continues(m_previous);
    auto prepare = [&](auto& desc) {
        desc.commandList = images.command_list;
        desc.renderSize = { frame.render_width, frame.render_height };
        desc.depth = images.depth;
        desc.motionVectors = images.motion;
        desc.jitterOffset = { frame.jitter_x, frame.jitter_y };
        desc.motionVectorScale = { frame.motion_vector_scale_x, frame.motion_vector_scale_y };
        desc.frameTimeDelta = frame.delta_ms;
        desc.cameraNear = frame.reversed_depth ? frame.far_plane : frame.near_plane;
        desc.cameraFar = frame.reversed_depth ? frame.near_plane : frame.far_plane;
        desc.cameraFovAngleVertical = frame.vertical_fov_radians;
        desc.viewSpaceToMetersFactor = 1.f;
        desc.reset = reset;
    };
    if (!generate) {
        ffxDispatchDescUpscale desc {};
        desc.header.type = FFX_API_DISPATCH_DESC_TYPE_UPSCALE;
        prepare(desc);
        desc.color = images.color;
        desc.output = images.output;
        desc.upscaleSize = { frame.output_width, frame.output_height };
        desc.preExposure = frame.pre_exposure;
        m_failed = m_api.Dispatch(&m_context, &desc.header) != FFX_API_RETURN_OK;
    } else {
        // Direct, synchronous generation into a dedicated texture. No swapchain
        // replacement and no interpolation of browser UI or unrelated tabs.
        ffxConfigureDescFrameGeneration config {};
        config.header.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION;
        config.frameGenerationEnabled = true;
        config.frameID = frame.frame_number;
        config.flags = FFX_FRAMEGENERATION_FLAG_NO_SWAPCHAIN_CONTEXT_NOTIFY;
        config.generationRect = { 0, 0, static_cast<int32_t>(frame.output_width), static_cast<int32_t>(frame.output_height) };

        ffxDispatchDescFrameGenerationPrepareV2 prep {};
        prep.header.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE_V2;
        prepare(prep);
        prep.frameID = config.frameID;
        auto const& camera = *images.camera;
        std::copy_n(camera.position.data(), 3, prep.cameraPosition);
        std::copy_n(camera.right.data(), 3, prep.cameraRight);
        std::copy_n(camera.up.data(), 3, prep.cameraUp);
        std::copy_n(camera.forward.data(), 3, prep.cameraForward);

        ffxDispatchDescFrameGeneration desc {};
        desc.header.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION;
        desc.commandList = images.command_list;
        desc.presentColor = images.color;
        desc.outputs[0] = images.output;
        desc.numGeneratedFrames = 1;
        desc.reset = reset;
        desc.backbufferTransferFunction = FFX_API_BACKBUFFER_TRANSFER_FUNCTION_SRGB;
        desc.minMaxLuminance[1] = 100.f;
        desc.generationRect = config.generationRect;
        desc.frameID = config.frameID;
        m_failed = m_api.Configure(&m_context, &config.header) != FFX_API_RETURN_OK
            || m_api.Dispatch(&m_context, &prep.header) != FFX_API_RETURN_OK
            || m_api.Dispatch(&m_context, &desc.header) != FFX_API_RETURN_OK;
    }
    if (m_failed)
        return Result::BackendError;
    m_previous = frame;
    return generate && reset ? Result::HistoryOnly : Result::Recorded;
}

}
