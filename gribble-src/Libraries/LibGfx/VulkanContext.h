/*
 * Copyright (c) 2024, Aliaksandr Kalenik <kalenik.aliaksandr@gmail.com>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#ifdef USE_VULKAN

#    include <AK/ByteString.h>
#    include <AK/Error.h>
#    include <AK/Function.h>
#    include <AK/Optional.h>
#    include <AK/Span.h>
#    include <AK/Vector.h>
#    include <LibGfx/DrmRenderNode.h>
#    include <LibGfx/GpuDeviceIdentity.h>
#    include <vulkan/vulkan.h>

namespace Gfx {

struct VulkanContext {
    uint32_t api_version { VK_API_VERSION_1_0 };
    VkInstance instance { VK_NULL_HANDLE };
    VkPhysicalDevice physical_device { VK_NULL_HANDLE };
    GpuDeviceIdentity device_identity;
    // Whether this is the device the context was asked to prefer, which tells the context's user that whoever asked
    // can import the memory it shares in any layout this device renders to.
    bool is_preferred_device { false };
    VkDevice logical_device { VK_NULL_HANDLE };
    VkQueue graphics_queue { VK_NULL_HANDLE };
    uint32_t graphics_queue_family { 0 };
    Vector<ByteString> enabled_instance_extensions;
    Vector<ByteString> enabled_device_extensions;
    bool can_sample_through_ycbcr_conversion { false };
#    ifdef USE_VULKAN_DMABUF_IMAGES
    VkCommandPool command_pool { VK_NULL_HANDLE };
    VkCommandBuffer command_buffer { VK_NULL_HANDLE };
    // The DRM render node of the device, for allocating memory outside of Vulkan.
    Optional<DrmRenderNode> render_node;
    struct
    {
        PFN_vkGetMemoryFdKHR get_memory_fd { nullptr };
        PFN_vkGetMemoryFdPropertiesKHR get_memory_fd_properties { nullptr };
        PFN_vkGetImageDrmFormatModifierPropertiesEXT get_image_drm_format_modifier_properties { nullptr };
    } ext_procs;
#    endif
};

struct OptionalVulkanExtensions {
    Function<Vector<ByteString>()> instance_requirements;
    Function<Vector<ByteString>(VkInstance, VkPhysicalDevice)> device_requirements;
};

// The preferred device is picked when it is present, since memory the context shares can only be imported on the same one.
ErrorOr<VulkanContext> create_vulkan_context(Optional<GpuDeviceIdentity> const& preferred_device = {}, OptionalVulkanExtensions* extensions = nullptr);
// The device a context would be created on, which the system probe describes without creating one.
ErrorOr<VkPhysicalDevice> pick_physical_device(VkInstance, Optional<GpuDeviceIdentity> const& preferred_device);
bool device_can_sample_through_ycbcr_conversion(VkPhysicalDevice);
GpuDeviceIdentity gpu_device_identity_of(VkPhysicalDevice);

#    ifdef USE_VULKAN_DMABUF_IMAGES
Optional<DrmRenderNode> render_node_of(VkPhysicalDevice);
#    endif

}

#endif
