/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <Compositor/DlssUpscaler.h>

#ifdef USE_NGX_VULKAN

#    include <Compositor/DlssNgxUtils.h>
#    include <nvsdk_ngx_helpers_vk.h>

namespace Compositor {

static bool is_nvidia_device(VkPhysicalDevice physical_device)
{
    VkPhysicalDeviceProperties properties {};
    vkGetPhysicalDeviceProperties(physical_device, &properties);
    constexpr uint32_t nvidia_vendor_id = 0x10DE;
    return properties.vendorID == nvidia_vendor_id;
}

DlssResult DlssVulkanDevice::instance_extensions(DlssRuntimeConfig const& config, ConsumeExtensions callback, void* context)
{
    if (!valid_dlss_config(config) || !callback)
        return { DlssStatus::InvalidInput };
    auto common = dlss_common_info(config);
    auto discovery = dlss_discovery_info(config, common);
    uint32_t count = 0;
    VkExtensionProperties* properties = nullptr;
    auto result = dlss_result(NVSDK_NGX_VULKAN_GetFeatureInstanceExtensionRequirements(&discovery, &count, &properties), DlssStatus::RuntimeUnavailable);
    if (result)
        callback(context, count, properties);
    return result;
}

DlssResult DlssVulkanDevice::device_extensions(DlssRuntimeConfig const& config, VkInstance instance, VkPhysicalDevice device, ConsumeExtensions callback, void* context)
{
    if (!valid_dlss_config(config) || !instance || !device || !callback)
        return { DlssStatus::InvalidInput };
    if (!is_nvidia_device(device))
        return { DlssStatus::UnsupportedAdapter };
    auto common = dlss_common_info(config);
    auto discovery = dlss_discovery_info(config, common);
    uint32_t count = 0;
    VkExtensionProperties* properties = nullptr;
    auto result = dlss_result(NVSDK_NGX_VULKAN_GetFeatureDeviceExtensionRequirements(instance, device, &discovery, &count, &properties), DlssStatus::RuntimeUnavailable);
    if (result)
        callback(context, count, properties);
    return result;
}

DlssResult DlssVulkanDevice::initialize(DlssRuntimeConfig const& config, DlssVulkanDeviceInfo const& gpu)
{
    if (m_device || !valid_dlss_config(config) || !gpu.instance || !gpu.device || !gpu.physical_device)
        return { DlssStatus::InvalidInput };
    if (!is_nvidia_device(gpu.physical_device))
        return { DlssStatus::UnsupportedAdapter };

    auto common = dlss_common_info(config);
    auto result = dlss_result(NVSDK_NGX_VULKAN_Init_with_ProjectID(config.project_id, NVSDK_NGX_ENGINE_TYPE_CUSTOM, "Gribble", config.data_directory,
        gpu.instance, gpu.physical_device, gpu.device, vkGetInstanceProcAddr, vkGetDeviceProcAddr, &common), DlssStatus::RuntimeUnavailable);
    if (!result)
        return result;

    m_device = gpu.device;
    result = dlss_result(NVSDK_NGX_VULKAN_GetCapabilityParameters(&m_capabilities), DlssStatus::RuntimeUnavailable);
    if (result)
        result = dlss_check_capabilities(m_capabilities);
    m_available = static_cast<bool>(result);
    return result;
}

DlssVulkanDevice::~DlssVulkanDevice()
{
    if (m_capabilities)
        NVSDK_NGX_VULKAN_DestroyParameters(m_capabilities);
    if (m_device)
        NVSDK_NGX_VULKAN_Shutdown1(m_device);
}

DlssResult DlssVulkanDevice::render_sizes(uint32_t width, uint32_t height, DlssQuality quality, DlssRenderSizes& sizes) const
{
    if (!m_available)
        return { DlssStatus::RuntimeUnavailable };
    return dlss_query_sizes(m_capabilities, width, height, quality, sizes);
}

DlssVulkanFeature::~DlssVulkanFeature()
{
    if (m_handle)
        NVSDK_NGX_VULKAN_ReleaseFeature(m_handle);
    if (m_parameters)
        NVSDK_NGX_VULKAN_DestroyParameters(m_parameters);
}

DlssResult DlssVulkanFeature::record_create(VkCommandBuffer commands, TemporalUpscalingFrame const& frame, DlssQuality quality)
{
    if (!commands || !frame.is_valid() || m_handle || m_parameters)
        return { DlssStatus::InvalidInput };
    DlssRenderSizes sizes {};
    if (auto result = m_device.render_sizes(frame.output_width, frame.output_height, quality, sizes); !result)
        return result;
    if (!dlss_can_render(frame, sizes))
        return { DlssStatus::UnsupportedRenderSize };

    auto result = dlss_result(NVSDK_NGX_VULKAN_AllocateParameters(&m_parameters));
    if (!result)
        return result;
    auto create = dlss_create_params(frame, quality);
    result = dlss_result(NGX_VULKAN_CREATE_DLSS_EXT1(m_device.m_device, commands, 1, 1, &m_handle, m_parameters, &create));
    if (result)
        set_created(frame);
    return result;
}

static bool texture_matches(DlssVulkanTexture const& texture, uint32_t width, uint32_t height)
{
    return texture.image && texture.view && texture.format != VK_FORMAT_UNDEFINED
        && texture.range.aspectMask && texture.range.baseMipLevel == 0 && texture.range.levelCount == 1
        && texture.range.baseArrayLayer == 0 && texture.range.layerCount == 1
        && texture.extent.width == width && texture.extent.height == height;
}

static NVSDK_NGX_Resource_VK resource(DlssVulkanTexture const& texture, bool write = false)
{
    return NVSDK_NGX_Create_ImageView_Resource_VK(texture.view, texture.image, texture.range, texture.format, texture.extent.width, texture.extent.height, write);
}

DlssResult DlssVulkanFeature::record_evaluate(VkCommandBuffer commands, TemporalUpscalingFrame const& frame, DlssVulkanFrame const& resources)
{
    if (!commands || !frame.is_valid())
        return { DlssStatus::InvalidInput };
    if (!feature_matches(frame))
        return { DlssStatus::RecreateFeature };
    if (!texture_matches(resources.color, frame.render_width, frame.render_height)
        || !texture_matches(resources.depth, frame.render_width, frame.render_height)
        || !texture_matches(resources.motion_vectors, frame.render_width, frame.render_height)
        || !texture_matches(resources.output, frame.output_width, frame.output_height)
        || resources.output.image == resources.color.image
        || resources.output.image == resources.depth.image
        || resources.output.image == resources.motion_vectors.image
        || frame.frame_number <= m_last_submitted_frame_number) {
        reset_history();
        return { DlssStatus::InvalidInput };
    }

    auto color = resource(resources.color);
    auto depth = resource(resources.depth);
    auto motion = resource(resources.motion_vectors);
    auto output = resource(resources.output, true);
    NVSDK_NGX_VK_DLSS_Eval_Params evaluate {};
    evaluate.Feature.pInColor = &color;
    evaluate.Feature.pInOutput = &output;
    evaluate.pInDepth = &depth;
    evaluate.pInMotionVectors = &motion;
    fill_dlss_evaluation(evaluate, frame, reset_required(frame));
    auto result = dlss_result(NGX_VULKAN_EVALUATE_DLSS_EXT(commands, m_handle, m_parameters, &evaluate));
    record_evaluation(frame, result);
    return result;
}

}
#endif
