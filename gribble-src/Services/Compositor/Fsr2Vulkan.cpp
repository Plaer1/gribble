/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "Fsr2Vulkan.h"

#include <cstddef>
#include <ffx_fsr2.h>
#include <optional>
#include <vector>
#include <vk/ffx_fsr2_vk.h>

namespace Compositor {

struct Fsr2Vulkan::Impl {
    FfxFsr2Context context {};
    std::vector<std::byte> scratch;
    VkDevice device { VK_NULL_HANDLE };
    TemporalUpscalingFrame configuration {};
    std::optional<TemporalUpscalingFrame> previous_frame;
    bool created { false };
};

Fsr2Vulkan::Fsr2Vulkan()
    : m_impl(std::make_unique<Impl>())
{
}

Fsr2Vulkan::~Fsr2Vulkan()
{
    if (m_impl->created)
        ffxFsr2ContextDestroy(&m_impl->context);
}

std::unique_ptr<Fsr2Vulkan> Fsr2Vulkan::create(VkPhysicalDevice physical_device, VkDevice device, PFN_vkGetDeviceProcAddr lookup, TemporalUpscalingFrame const& frame)
{
    if (!physical_device || !device || !lookup || !frame.is_valid())
        return {};

    VkPhysicalDeviceProperties properties {};
    vkGetPhysicalDeviceProperties(physical_device, &properties);
    if (properties.apiVersion < VK_API_VERSION_1_1
        || properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU
        || frame.render_width < 64 || frame.render_height < 64
        || frame.output_width > properties.limits.maxImageDimension2D
        || frame.output_height > properties.limits.maxImageDimension2D)
        return {};

    auto supports_format = [&](VkFormat format, VkFormatFeatureFlags required) {
        VkFormatProperties format_properties {};
        vkGetPhysicalDeviceFormatProperties(physical_device, format, &format_properties);
        return (format_properties.optimalTilingFeatures & required) == required;
    };
    if (!supports_format(VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT)
        || !supports_format(VK_FORMAT_R32_SFLOAT, VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)
        || !supports_format(VK_FORMAT_R16G16_SFLOAT, VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT))
        return {};

    size_t scratch_size = ffxFsr2GetScratchMemorySizeVK(physical_device);
    if (!scratch_size)
        return {};

    auto backend = std::unique_ptr<Fsr2Vulkan>(new Fsr2Vulkan);
    auto& impl = *backend->m_impl;
    impl.device = device;
    impl.configuration = frame;
    impl.scratch.resize(scratch_size);

    FfxFsr2ContextDescription description {};
    description.device = ffxGetDeviceVK(device);
    description.maxRenderSize = { frame.render_width, frame.render_height };
    description.displaySize = { frame.output_width, frame.output_height };
    description.flags = FFX_FSR2_ENABLE_AUTO_EXPOSURE;
    if (frame.reversed_depth)
        description.flags |= FFX_FSR2_ENABLE_DEPTH_INVERTED;

    if (ffxFsr2GetInterfaceVK(&description.callbacks, impl.scratch.data(), scratch_size, physical_device, lookup) != FFX_OK)
        return {};
    if (ffxFsr2ContextCreate(&impl.context, &description) != FFX_OK)
        return {};
    impl.created = true;
    return backend;
}

Fsr2Vulkan::Result Fsr2Vulkan::record(VkCommandBuffer commands, TemporalUpscalingFrame const& frame, Fsr2VulkanImage const& color, Fsr2VulkanImage const& depth, Fsr2VulkanImage const& motion, Fsr2VulkanImage const& output)
{
    auto& impl = *m_impl;
    if (!commands || !frame.is_valid())
        return Result::InvalidFrame;

    auto const& config = impl.configuration;
    if (frame.document_id != config.document_id || frame.surface_generation != config.surface_generation
        || frame.render_width != config.render_width || frame.render_height != config.render_height
        || frame.output_width != config.output_width || frame.output_height != config.output_height
        || frame.reversed_depth != config.reversed_depth)
        return Result::IncompatibleConfiguration;

    auto matches = [&](Fsr2VulkanImage const& image, uint32_t width, uint32_t height, VkImageUsageFlags usage) {
        return image.device == impl.device && image.image && image.view
            && image.extent.width == width && image.extent.height == height && (image.usage & usage) == usage;
    };
    if (!matches(color, frame.render_width, frame.render_height, VK_IMAGE_USAGE_SAMPLED_BIT)
        || !matches(depth, frame.render_width, frame.render_height, VK_IMAGE_USAGE_SAMPLED_BIT)
        || !matches(motion, frame.render_width, frame.render_height, VK_IMAGE_USAGE_SAMPLED_BIT)
        || !matches(output, frame.output_width, frame.output_height, VK_IMAGE_USAGE_STORAGE_BIT)
        || output.image == color.image || output.image == depth.image || output.image == motion.image
        || color.format != VK_FORMAT_R16G16B16A16_SFLOAT || depth.format != VK_FORMAT_R32_SFLOAT
        || motion.format != VK_FORMAT_R16G16_SFLOAT || output.format != color.format)
        return Result::InvalidFrame;

    if (impl.previous_frame && frame.frame_number <= impl.previous_frame->frame_number)
        return Result::InvalidFrame;

    auto texture = [&](Fsr2VulkanImage const& image, FfxResourceStates state) {
        return ffxGetTextureResourceVK(&impl.context, image.image, image.view, image.extent.width, image.extent.height, image.format, nullptr, state);
    };
    FfxFsr2DispatchDescription dispatch {};
    dispatch.commandList = ffxGetCommandListVK(commands);
    dispatch.color = texture(color, FFX_RESOURCE_STATE_COMPUTE_READ);
    dispatch.depth = texture(depth, FFX_RESOURCE_STATE_COMPUTE_READ);
    dispatch.motionVectors = texture(motion, FFX_RESOURCE_STATE_COMPUTE_READ);
    dispatch.output = texture(output, FFX_RESOURCE_STATE_UNORDERED_ACCESS);
    dispatch.jitterOffset = { frame.jitter_x, frame.jitter_y };
    dispatch.motionVectorScale = { frame.motion_vector_scale_x, frame.motion_vector_scale_y };
    dispatch.renderSize = { frame.render_width, frame.render_height };
    dispatch.cameraNear = frame.reversed_depth ? frame.far_plane : frame.near_plane;
    dispatch.cameraFar = frame.reversed_depth ? frame.near_plane : frame.far_plane;
    dispatch.cameraFovAngleVertical = frame.vertical_fov_radians;
    dispatch.viewSpaceToMetersFactor = 1.f;
    dispatch.frameTimeDelta = frame.delta_ms;
    dispatch.preExposure = frame.pre_exposure;
    dispatch.reset = !impl.previous_frame || !frame.continues(*impl.previous_frame);

    if (ffxFsr2ContextDispatch(&impl.context, &dispatch) != FFX_OK) {
        impl.previous_frame.reset();
        return Result::BackendError;
    }

    impl.previous_frame = frame;
    return Result::Success;
}

}
